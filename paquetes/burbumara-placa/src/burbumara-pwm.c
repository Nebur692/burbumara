/*
 * burbumara-pwm <channel> <period> <duty>   (duty 0: the channel off)
 *
 * HiSilicon's PWM driver (/dev/pwm, open_pwm.ko on OpenIPC): one ioctl,
 * period and duty in the PWM block's clock cycles (3000 = 1 kHz, the
 * stock firmware's period for the infrared LEDs). The driver has no read
 * back. The pin must be muxed to the PWM first (placa.conf, IRLED_PWM_MUX).
 *
 * BurbuMara (c) Nebur692 - GPL-2.0
 */
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/ioctl.h>
#include <unistd.h>

#define PWM_CMD_WRITE 0x01

struct pwm_data {
	unsigned char pwm_num;
	unsigned int duty;
	unsigned int period;
	unsigned char enable;
};

int main(int argc, char **argv)
{
	if (argc != 4) {
		fprintf(stderr, "Usage: %s <channel> <period> <duty>\n", argv[0]);
		return 2;
	}
	struct pwm_data d = {
		.pwm_num = (unsigned char)atoi(argv[1]),
		.period = (unsigned int)strtoul(argv[2], NULL, 0),
		.duty = (unsigned int)strtoul(argv[3], NULL, 0),
	};
	if (!d.period) {
		fprintf(stderr, "%s: the period cannot be 0\n", argv[0]);
		return 2;
	}
	if (d.duty > d.period)
		d.duty = d.period;
	d.enable = d.duty ? 1 : 0;
	int fd = open("/dev/pwm", O_RDWR);
	if (fd < 0) {
		perror("/dev/pwm");
		return 1;
	}
	int r = ioctl(fd, PWM_CMD_WRITE, &d);
	if (r)
		perror("ioctl");
	close(fd);
	return r ? 1 : 0;
}
