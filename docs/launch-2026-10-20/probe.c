#include "nnnix.h"
#include "../../kernel/kmem.h"
#include "../../kernel/task.h"

int main(int argc, char **argv)
{
    const char mode = argc > 1 ? argv[1][0] : 'p';
    uint8_t *frame = malloc(1024);
    int input = sys_open("/dev/input", O_RDONLY | O_NONBLOCK);
    int lcd = sys_open("/dev/lcd", O_WRONLY);
    int usb = sys_open("/usb/d", O_RDONLY);
    int net = sys_socket(NN_SOCK_UDP);
    int bound = net >= 0 ? sys_listen(net, 24462) : -1;
    struct kmem_stats m;
    sys_meminfo(&m);
    printf("probe: mode=%c free=%u largest=%u\n", mode, m.free, m.largest);
    int shells = 0;
    struct task_info ti[3];
    for (int skip = 0, n; (n = sys_ps(ti, 3, skip)) > 0; skip += n)
        for (int i = 0; i < n; ++i) if (!strcmp(ti[i].name, "nsh") || !strcmp(ti[i].name, "init")) ++shells;
    printf("probe: shells=%d tty=%d argv=%s\n", shells, sys_isatty(1), argc > 2 ? argv[2] : "none");
    int ok = frame && input >= 0 && lcd >= 0 && usb >= 0 && net >= 0 && !bound;
    if (frame && lcd >= 0) {
        memset(frame, 0xaa, 1024);
        ok &= sys_write(lcd, frame, 1024) == 1024;
    }
    if (usb >= 0) { uint8_t byte; ok &= sys_read(usb, &byte, 1) == 1; }
    printf("probe: devices=%s\n", ok ? "OK" : "FAIL");
    if (mode == 'l') {
        uint8_t *large = malloc(6000);
        printf("probe: malloc6000=%s\n", large ? "OK" : "FAIL");
        if (large) {
            for (unsigned i = 0; i < 6000; ++i) large[i] = (uint8_t)(i * 7);
            sys_sleep(100);
            for (unsigned i = 0; i < 6000; ++i) if (large[i] != (uint8_t)(i * 7)) ok = 0;
            free(large);
        } else ok = 0;
    } else if (mode == 'h') {
        uint8_t packet[32];
        int n = sys_read(net, packet, sizeof packet);
        int sent = n > 0 ? sys_write(net, packet, (unsigned)n) : -1;
        printf("probe: UDP=%d/%d\n", n, sent);
        ok &= n == 12 && sent == n;
        int keyboard = 0, mouse = 0;
        uint32_t until = sys_uptime() + 3500;
        do {
            struct nn_input_event events[4];
            n = sys_read(input, events, sizeof events);
            for (int i = 0; i < n / (int)sizeof events[0]; ++i) {
                if (events[i].type == NN_INPUT_KEY && events[i].value) keyboard = 1;
                if (events[i].type == NN_INPUT_MOUSE) mouse = 1;
            }
            sys_sleep(10);
        } while ((int32_t)(sys_uptime() - until) < 0);
        printf("probe: keyboard=%d mouse=%d\n", keyboard, mouse);
        ok &= keyboard && mouse;
    } else if (mode == 's') {
        printf("probe: spinning\n");
        for (;;) __asm volatile("");
    }
    if (net >= 0) sys_close(net);
    if (usb >= 0) sys_close(usb);
    if (lcd >= 0) sys_close(lcd);
    if (input >= 0) sys_close(input);
    free(frame);
    printf("probe: result=%s\n", ok ? "OK" : "FAIL");
    return ok ? 0 : 1;
}
