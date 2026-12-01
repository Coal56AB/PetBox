#include "battery.h"

/* Индекс соответствует шагу 10 процентов. До 90 процентов используется кривая LiPo
   Zephyr. Последняя точка BAT_OUT измерена на плате с полностью заряженной батареей. */
static const int ocv_mv[] = { 3306, 3687, 3741, 3775, 3793, 3821, 3884, 3945, 4008, 4086, 4116 };

/* Линейная интерполяция и шаг 5 процентов ограничивают ложную точность */
static int Estimate(int mv)
{
    if (mv <= ocv_mv[0])
        return 0;
    for (unsigned index = 1; index < sizeof(ocv_mv) / sizeof(ocv_mv[0]); ++index) {
        if (mv <= ocv_mv[index]) {
            int span = ocv_mv[index] - ocv_mv[index - 1];
            int fifths = (2 * (mv - ocv_mv[index - 1]) + span / 2) / span;
            return (int)(index - 1) * 10 + fifths * 5;
        }
    }
    return 100;
}

/* Нулевое напряжение работающей штатной платы соответствует разомкнутой цепи BAT */
void Battery_Update(Battery_t *battery, int mv)
{
    BatteryMode_t observed = BAT_UNKNOWN;
    if (mv >= 0 && mv <= 150)
        observed = BAT_USB_ONLY;
    else if (mv >= 2500 && mv <= 4350)
        observed = BAT_CONNECTED;

    /* Ошибка АЦП сразу снимает устаревшие показания */
    if (observed == BAT_UNKNOWN) {
        *battery = (Battery_t){ .percent = -1 };
        return;
    }
    if (observed != battery->candidate) {
        battery->candidate = observed;
        return;
    }

    if (observed == BAT_CONNECTED) {
        if (battery->mode != BAT_CONNECTED)
            battery->filtered_mv = mv;
        else
            battery->filtered_mv += (mv - battery->filtered_mv) / 4;
        battery->percent = Estimate(battery->filtered_mv);
    }
    else {
        battery->percent = -1;
        battery->filtered_mv = 0;
    }
    battery->mode = observed;
}
