#include <fcntl.h>
#include <linux/i2c-dev.h>
#include <linux/i2c.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/ioctl.h>
#include <unistd.h>

#define BM 0x1A
static int fd;

static int rd(uint8_t addr, uint8_t reg, uint8_t *buf, int n)
{
    struct i2c_msg m[2] = {{addr, 0, 1, &reg}, {addr, I2C_M_RD, (uint16_t)n, buf}};
    struct i2c_rdwr_ioctl_data d = {m, 2};
    return ioctl(fd, I2C_RDWR, &d) == 2 ? 0 : -1;
}

static int wr(uint8_t addr, uint8_t reg, uint8_t v)
{
    uint8_t b[2] = {reg, v};
    struct i2c_msg m = {addr, 0, 2, b};
    struct i2c_rdwr_ioctl_data d = {&m, 1};
    return ioctl(fd, I2C_RDWR, &d) == 1 ? 0 : -1;
}

static long sysfs(const char *p)
{
    char b[64] = {0};
    FILE *f = fopen(p, "r");
    if (!f) return -1;
    fgets(b, sizeof(b), f);
    fclose(f);
    return atol(b);
}

int main(int argc, char **argv)
{
    char dev[32];
    uint8_t si[2], con3, st, car[4], cur[2];
    int i;
    snprintf(dev, sizeof(dev), "/dev/i2c-%s", argc > 1 ? argv[1] : "5");
    if ((fd = open(dev, O_RDWR)) < 0) { perror(dev); return 1; }
    if (argc > 2) {
        int r, all = argc > 3;
        uint8_t a = all ? (uint8_t)strtol(argv[3], NULL, 16) : BM;
        for (r = all ? 0 : 0x60; r < 0x100; r++) {
            uint8_t v;
            if (!all && r == 0x80) r = 0xE0;
            if (r % 16 == 0) printf("\n%02x:", r);
            printf(rd(a, (uint8_t)r, &v, 1) ? " --" : " %02x", v);
        }
        printf("\n");
        return 0;
    }

    if (rd(BM, 0xF9, si, 2)) { perror("read SYSTEM_INFO_CON0"); return 1; }
    rd(BM, 0x70, &con3, 1);
    wr(BM, 0x70, con3 | 0x01);
    for (i = 0; i < 1000; i++) { rd(BM, 0x6F, &st, 1); if (st & 0x80) break; }
    rd(BM, 0x78, car, 4);
    rd(BM, 0xE7, cur, 2);
    wr(BM, 0x70, (con3 & ~0x01) | 0x08);
    for (i = 0; i < 1000; i++) { rd(BM, 0x6F, &st, 1); if (!(st & 0x80)) break; }
    wr(BM, 0x70, con3 & ~0x09);

    uint16_t s = si[0] | si[1] << 8;
    uint32_t c = car[0] | car[1] << 8 | car[2] << 16 | (uint32_t)car[3] << 24;
    int16_t  a = (int16_t)(cur[0] | cur[1] << 8);
    printf("SYSTEM_INFO_CON0 %04x -> soc field %u\n", s, s >> 9);
    printf("CAR raw %08x (%d)  CUR raw %04x (%d)\n", c, (int32_t)c, (uint16_t)a, a);
    printf("kernel: capacity %ld%%  current_now %ld uA  charge_counter %ld uAh  voltage_now %ld uV  charge_full %ld uAh\n",
           sysfs("/sys/class/power_supply/battery/capacity"),
           sysfs("/sys/class/power_supply/battery/current_now"),
           sysfs("/sys/class/power_supply/battery/charge_counter"),
           sysfs("/sys/class/power_supply/battery/voltage_now"),
           sysfs("/sys/class/power_supply/battery/charge_full"));
    return 0;
}
