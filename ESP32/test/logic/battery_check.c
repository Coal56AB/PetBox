#include "battery.h"
#include <assert.h>
#include <stdio.h>

/* Проверяет питание от USB, переключение под питанием и недостоверный АЦП */
int main(void)
{
    Battery_t battery = { .percent = -1 };
    Battery_Update(&battery, 24);
    Battery_Update(&battery, 18);
    assert(battery.mode == BAT_USB_ONLY && battery.percent == -1);
    Battery_Update(&battery, 3821);
    assert(battery.mode == BAT_USB_ONLY);
    Battery_Update(&battery, 3821);
    assert(battery.mode == BAT_CONNECTED && battery.percent == 50);

    Battery_Update(&battery, 0);
    Battery_Update(&battery, 3820);
    assert(battery.mode == BAT_CONNECTED && battery.percent == 50);
    Battery_Update(&battery, -1);
    assert(battery.mode == BAT_UNKNOWN && battery.percent == -1);
    Battery_Update(&battery, 900);
    assert(battery.mode == BAT_UNKNOWN);

    Battery_Update(&battery, 4116);
    Battery_Update(&battery, 4116);
    assert(battery.mode == BAT_CONNECTED && battery.percent == 100);
    Battery_Update(&battery, 4200);
    assert(battery.percent == 100);

    int previous = 0;
    for (int mv = 2500; mv <= 4350; mv += 2) {
        battery = (Battery_t){0};
        Battery_Update(&battery, mv);
        Battery_Update(&battery, mv);
        assert(battery.percent >= previous && battery.percent <= 100 && battery.percent % 5 == 0);
        previous = battery.percent;
    }
    assert(previous == 100);
    puts("battery: OK");
    return 0;
}
