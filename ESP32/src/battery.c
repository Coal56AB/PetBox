#include "battery.h"

/* Опорная кривая LiPo, индекс соответствует шагу 10 процентов, значения в мВ */
static const int ocv_mv[] = { 3306, 3687, 3741, 3775, 3793, 3821, 3884, 3945, 4008, 4086, 4177 };

/* Обе границы растягивают одну кривую, ее внутренние точки сохраняют порядок */
static int Permille(int mv, int empty_mv, int full_mv)
{
    if (mv <= empty_mv)
        return 0;
    if (mv >= full_mv)
        return 1000;
    int span = full_mv - empty_mv;
    int position = (mv - empty_mv) * (ocv_mv[10] - ocv_mv[0]);
    for (int band = 1; band <= 10; ++band) {
        int upper = (ocv_mv[band] - ocv_mv[0]) * span;
        if (position <= upper) {
            int width = (ocv_mv[band] - ocv_mv[band - 1]) * span;
            return band * 100 - ((upper - position) * 100 + width / 2) / width;
        }
    }
    return 1000;
}

/* Медиана трех отсчетов отсекает единичный выброс до медленного фильтра */
static int Median(int a, int b, int c)
{
    if (a > b) {
        int swap = a;
        a = b;
        b = swap;
    }
    if (c < a)
        return a;
    if (c > b)
        return b;
    return c;
}

/* Нулевое напряжение работающей штатной платы соответствует разомкнутой цепи BAT */
void Battery_Update(Battery_t *battery, int mv, int empty_mv, int full_mv)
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
        int fresh = battery->mode != BAT_CONNECTED;
        if (fresh) {
            battery->filter_q8 = mv * 256;
            battery->previous_mv = mv;
            battery->older_mv = mv;
        }
        int clean_mv = Median(mv, battery->previous_mv, battery->older_mv);
        battery->older_mv = battery->previous_mv;
        battery->previous_mv = mv;
        battery->filter_q8 += (clean_mv * 256 - battery->filter_q8) / 16;
        battery->filtered_mv = (battery->filter_q8 + 128) / 256;

        /* При новых границах или батарее индикация сразу получает новую шкалу */
        int charge = Permille(battery->filtered_mv, empty_mv, full_mv);
        int changed = battery->empty_mv != empty_mv || battery->full_mv != full_mv;
        int difference = charge - battery->percent * 10;
        if (fresh || changed || charge == 0 || charge == 1000 || difference >= 8 || difference <= -8) {
            if (fresh || changed || battery->percent != 100 || battery->filtered_mv <= full_mv - 10)
                battery->percent = (charge + 5) / 10;
        }
        battery->empty_mv = empty_mv;
        battery->full_mv = full_mv;
    }
    else {
        battery->percent = -1;
        battery->filtered_mv = 0;
    }
    battery->mode = observed;
}
