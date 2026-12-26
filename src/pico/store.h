/* store.h - the settings in the flash. They stay when another firmware is loaded */
#ifndef STORE_H
#define STORE_H

#include "net.h"

bool store_load(net_settings_t *s);              /* FALSE: nothing there */
bool store_save(const net_settings_t *s);        /* stops both cores for about 50 ms */

#endif
