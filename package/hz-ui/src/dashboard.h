/*
 * Instrument cluster for the Dashboard app, after the Tina HMI's BMW-style
 * cluster: speedometer and tachometer in the middle under an arched cowl,
 * coolant and fuel gauges behind them at the lower sides, mileage and
 * gear boxes, indicator arrows and beam lamps (dim when off). Everything is
 * laid out relative to the parent's size (dashboard_create), so it scales
 * with the area it gets. One dashboard at a time; the setters do nothing
 * without one.
 */
#ifndef HZ_DASHBOARD_H
#define HZ_DASHBOARD_H

#include "lvgl.h"
#include <stdbool.h>

void dashboard_create(lv_obj_t *parent);	/* fills parent; ends with its deletion */
void dashboard_set_speed(int kmh);		/* < 0: no data (needle at the start) */
void dashboard_set_odometer(int km);		/* mileage box; < 0: "-" */
void dashboard_set_rpm(int rpm);
void dashboard_set_fuel(int percent);
void dashboard_set_temperature(int celsius);
void dashboard_set_left_indicator(bool on);
void dashboard_set_right_indicator(bool on);
void dashboard_set_highbeam(bool on);
void dashboard_set_lowbeam(bool on);
void dashboard_set_gear(int gear);		/* < 0 unknown, 0 neutral, 7 reverse, else 1..6 */

#endif
