#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <pthread.h>
#include <gpiod.h>

#include "r_gpio.h"

#define RGPIO_CONSUMER "r_gpio"
#define RGPIO_COUNT 58

//handle to RPi GPIO chip, opened only once at initialization
struct gpiod_chip* rpi_chip = NULL;

//info about all GPIOs
struct gpio_info
{
    struct gpiod_line* line;
    pthread_t interrupt;
    int hasInterrupt;
};

//array of informations about all GPIOs
struct gpio_info gpios[RGPIO_COUNT];

void tryInitGpio()
{
    if(rpi_chip == NULL)
        rpi_chip = gpiod_chip_open_by_name("gpiochip0");
}

int setMode(int pin, int mode)
{
    tryInitGpio();

    if (pin < 0 || pin >= RGPIO_COUNT) {
        errno = EINVAL;
        return -1;
    }
    if (!rpi_chip)
        return -1;

    detachInterrupt(pin);
    if (gpios[pin].line)
        gpiod_line_release(gpios[pin].line);
    gpios[pin].line = gpiod_chip_get_line(rpi_chip, pin);
    if (!gpios[pin].line) return -1;

    switch(mode)
    {
        case OUTPUT:
            return gpiod_line_request_output(gpios[pin].line, RGPIO_CONSUMER, 0);

        case INPUT:
            return gpiod_line_request_input(gpios[pin].line, RGPIO_CONSUMER);

        case ISR_RISING:
            return gpiod_line_request_rising_edge_events(gpios[pin].line, RGPIO_CONSUMER);

        case ISR_FALLING:
            return gpiod_line_request_falling_edge_events(gpios[pin].line, RGPIO_CONSUMER);

        case ISR_BOTH:
            return gpiod_line_request_both_edges_events(gpios[pin].line, RGPIO_CONSUMER);
            
        default:
            return -1;
    }
}

int digitalWriteChecked(int pin, int value)
{
    if (pin < 0 || pin >= RGPIO_COUNT || !gpios[pin].line) {
        errno = EINVAL;
        return -1;
    }
    return gpiod_line_set_value(gpios[pin].line, value);
}

void digitalWrite(int pin, int value)
{
    digitalWriteChecked(pin, value);
}

int digitalRead(int pin)
{
    if(pin < 0 || pin >= RGPIO_COUNT || !gpios[pin].line) return -1;

    return gpiod_line_get_value(gpios[pin].line);
}

int waitInterrupt(int pin)
{
    if (pin < 0 || pin >= RGPIO_COUNT || !gpios[pin].line)
        return -1;

    struct gpiod_line_event event;
    if (gpiod_line_event_wait(gpios[pin].line, NULL) <= 0 ||
        gpiod_line_event_read(gpios[pin].line, &event) < 0)
        return -1;
    return event.event_type;
}

struct interruptArgs
{
    int pin;
    void (*callback)(void);
    void (*callbackArg)(void*);
    void (*callbackEdge)(int, int, void*);
    void* params;
};

static void* interruptThread(void* data)
{
    struct interruptArgs args = *(struct interruptArgs*)data;
    free(data);
    for (;;) {
        int edge = waitInterrupt(args.pin);
        if (edge < 0) {
            if (errno == EINTR)
                continue;
            fprintf(stderr, "GPIO %d event read failed\n", args.pin);
            if (args.callbackEdge) {
                pthread_setcancelstate(PTHREAD_CANCEL_DISABLE, NULL);
                args.callbackEdge(args.pin, -1, args.params);
            }
            return NULL;
        }
        pthread_setcancelstate(PTHREAD_CANCEL_DISABLE, NULL);
        if (args.callbackEdge)
            args.callbackEdge(args.pin, edge, args.params);
        else if (args.callbackArg)
            args.callbackArg(args.params);
        else
            args.callback();
        pthread_setcancelstate(PTHREAD_CANCEL_ENABLE, NULL);
    }
}

static int attach(int mode, struct interruptArgs args)
{
    if (mode != ISR_RISING && mode != ISR_FALLING && mode != ISR_BOTH) {
        errno = EINVAL;
        return -1;
    }
    if (setMode(args.pin, mode) < 0)
        return -1;

    struct interruptArgs* data = malloc(sizeof(*data));
    if (!data) {
        gpiod_line_release(gpios[args.pin].line);
        gpios[args.pin].line = NULL;
        return -1;
    }
    *data = args;
    struct gpio_info* gpio = &gpios[args.pin];
    // Inherit the service scheduling policy and priority.
    int result = pthread_create(&gpio->interrupt, NULL, interruptThread, data);
    if (result != 0) {
        free(data);
        gpiod_line_release(gpio->line);
        gpio->line = NULL;
        errno = result;
        return -1;
    }
    gpio->hasInterrupt = 1;
    return 0;
}

int attachInterruptEdge(int pin, int mode, void(*callback)(int, int, void*), void* params)
{
    return attach(mode, (struct interruptArgs){pin, NULL, NULL, callback, params});
}

int attachInterruptArg(int pin, int mode, void(*callback)(void*), void* params)
{
    return attach(mode, (struct interruptArgs){pin, NULL, callback, NULL, params});
}

int attachInterrupt(int pin, int mode, void(*callback)(void))
{
    return attach(mode, (struct interruptArgs){pin, callback, NULL, NULL, NULL});
}

void detachInterrupt(int pin)
{
    if (pin < 0 || pin >= RGPIO_COUNT || !gpios[pin].hasInterrupt)
        return;
    pthread_cancel(gpios[pin].interrupt);
    pthread_join(gpios[pin].interrupt, NULL);
    gpios[pin].hasInterrupt = 0;
    gpiod_line_release(gpios[pin].line);
    gpios[pin].line = NULL;
}
