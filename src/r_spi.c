#include <unistd.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/ioctl.h>
#include <linux/spi/spidev.h>
#include <pthread.h>
#include <stdbool.h>
#include <sys/fcntl.h> 

#include "r_spi.h"

#define SPI_CNT 6

struct spi_info
{
    int spi;
    int mode;
    int speed;
};

static struct spi_info spis[SPI_CNT] = {
    {-1, 0, 0}, {-1, 0, 0}, {-1, 0, 0},
    {-1, 0, 0}, {-1, 0, 0}, {-1, 0, 0}
};

static bool isOpen(int spi)
{
    return spi >= 0 && spi < SPI_CNT && spis[spi].spi >= 0;
}

static int openSpi(int spi, uint32_t speed, uint8_t mode)
{
    if (spi < 0 || spi >= SPI_CNT) {
        errno = EINVAL;
        return -1;
    }
    if (isOpen(spi)) {
        errno = EBUSY;
        return -1;
    }

    char device[32];
    snprintf(device, sizeof(device), "/dev/spidev%d.0", spi);
    int fd = open(device, O_RDWR | O_CLOEXEC);
    if (fd < 0)
        return -1;

    uint8_t bits = 8;
    if (ioctl(fd, SPI_IOC_WR_MODE, &mode) < 0 ||
        ioctl(fd, SPI_IOC_WR_BITS_PER_WORD, &bits) < 0 ||
        (speed && ioctl(fd, SPI_IOC_WR_MAX_SPEED_HZ, &speed) < 0)) {
        int error = errno;
        close(fd);
        errno = error;
        return -1;
    }
    spis[spi] = (struct spi_info){fd, mode, speed};
    return 0;
}

void begin(int spi)
{
    if (spi >= 0 && spi < SPI_CNT && !isOpen(spi))
        openSpi(spi, spis[spi].speed, spis[spi].mode);
}

int beginConfigured(int spi, int speed, int noCS)
{
    if (speed <= 0) {
        errno = EINVAL;
        return -1;
    }
    return openSpi(spi, speed, noCS == DISABLE_CS ? SPI_NO_CS : SPI_MODE_0);
}

void rduinoCloseSpi(int spi)
{
    if (isOpen(spi)) {
        close(spis[spi].spi);
        spis[spi].spi = -1;
    }
}

void end(int spi)
{
    rduinoCloseSpi(spi);
}

void setBitOrder(int spi, int order)
{
    if (!isOpen(spi))
        return;

    if(order == LSBFIRST)
        spis[spi].mode |= SPI_LSB_FIRST;
    else
        spis[spi].mode &= ~SPI_LSB_FIRST;

    uint8_t configuredMode = spis[spi].mode;
    ioctl(spis[spi].spi, SPI_IOC_WR_MODE, &configuredMode);
}

void setClockSpeed(int spi, int speed)
{
    if (!isOpen(spi))
        return;

    spis[spi].speed = speed;

    ioctl(spis[spi].spi, SPI_IOC_WR_MAX_SPEED_HZ, &spis[spi].speed);
}

void setDataMode(int spi, int mode)
{
    if (!isOpen(spi))
        return;

    spis[spi].mode &= ~0x03;

    switch(mode)
    {
        case SPI_MODE0:
            spis[spi].mode |= SPI_MODE_0;
            break;

        case SPI_MODE1:
            spis[spi].mode |= SPI_MODE_1;
            break;

        case SPI_MODE2:
            spis[spi].mode |= SPI_MODE_2;
            break;

        case SPI_MODE3:
            spis[spi].mode |= SPI_MODE_3;
            break;
    }

    uint8_t configuredMode = spis[spi].mode;
    ioctl(spis[spi].spi, SPI_IOC_WR_MODE, &configuredMode);
}

void setNoCS(int spi, int disable)
{
    if (!isOpen(spi))
        return;

    if(disable == DISABLE_CS)
        spis[spi].mode |= SPI_NO_CS;
    else
        spis[spi].mode &= ~SPI_NO_CS;

    uint8_t configuredMode = spis[spi].mode;
    ioctl(spis[spi].spi, SPI_IOC_WR_MODE, &configuredMode);
}

int transfer(int spi, void* tx, void* rx, int length)
{
    if (!isOpen(spi) || length <= 0) {
        errno = EINVAL;
        return -1;
    }
    struct spi_ioc_transfer tr = {
		.tx_buf = (uintptr_t)tx,
		.rx_buf = (uintptr_t)rx,
		.len = length,
		.delay_usecs = 0,
		.speed_hz = spis[spi].speed,
		.bits_per_word = 8,
	};

    return ioctl(spis[spi].spi, SPI_IOC_MESSAGE(1), &tr);
}

struct interruptAttr_spi
{
    int spi;
    struct spi_ioc_transfer tr;
    void(*callback)();
    void* params;
    volatile bool copied;
};

void* interruptThread_spi(void* attr)
{
    int spi = ((struct interruptAttr_spi*)attr)->spi;
    struct spi_ioc_transfer tr = ((struct interruptAttr_spi*)attr)->tr;
    void(*callback)() = ((struct interruptAttr_spi*)attr)->callback;

    ((struct interruptAttr_spi*)attr)->copied = true;

    int ret =  ioctl(spis[spi].spi, SPI_IOC_MESSAGE(1), &tr);
    
    if(ret > 0)
        callback();

    return NULL;
}

void* interruptThreadArg_spi(void* attr)
{
    int spi = ((struct interruptAttr_spi*)attr)->spi;
    struct spi_ioc_transfer tr = ((struct interruptAttr_spi*)attr)->tr;
    void(*callback)(void*) = ((struct interruptAttr_spi*)attr)->callback;
    void* params = ((struct interruptAttr_spi*)attr)->params;
    ((struct interruptAttr_spi*)attr)->copied = true;

    int ret =  ioctl(spis[spi].spi, SPI_IOC_MESSAGE(1), &tr);
    if(ret > 0)
        callback(params);

    return NULL;
}

int transferInterruptArg(int spi, void* tx, void* rx, int length, void(*callback)(void*), void* params)
{
    struct spi_ioc_transfer tr = {
		.tx_buf = (uintptr_t)tx,
		.rx_buf = (uintptr_t)rx,
		.len = length,
		.delay_usecs = 0,
		.speed_hz = spis[spi].speed,
		.bits_per_word = 8,
	};

    pthread_t tid;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    pthread_attr_setschedpolicy(&attr, SCHED_FIFO);
    struct sched_param shparam = {sched_get_priority_max(SCHED_FIFO)};
    pthread_attr_setschedparam(&attr, &shparam);
    
    struct interruptAttr_spi intAttr = {spi, tr, callback, params, 0};
    int ret = pthread_create(&tid, &attr, &interruptThreadArg_spi, &intAttr);
    
    if(ret < 0) return ret;

    while(intAttr.copied == false) {};
    return tid;
}


int transferInterrupt(int spi, void* tx, void* rx, int length, void(*callback)(int))
{
    struct spi_ioc_transfer tr = {
		.tx_buf = (uintptr_t)tx,
		.rx_buf = (uintptr_t)rx,
		.len = length,
		.delay_usecs = 0,
		.speed_hz = spis[spi].speed,
		.bits_per_word = 8,
	};

    pthread_t tid;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    pthread_attr_setschedpolicy(&attr, SCHED_FIFO);
    struct sched_param shparam = {sched_get_priority_max(SCHED_FIFO)};
    pthread_attr_setschedparam(&attr, &shparam);
    
    struct interruptAttr_spi intAttr = {spi, tr, callback, NULL, 0};
    int ret = pthread_create(&tid, &attr, &interruptThread_spi, &intAttr);
    
    if(ret < 0) return ret;

    while(intAttr.copied == false) {};
    return tid;
}
