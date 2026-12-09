#ifndef _PSX_MEMORY_CARD_H
#define _PSX_MEMORY_CARD_H

#include <stdbool.h>
struct controller_instance;
#include <stdint.h>
#include "psx_controller.h"

struct psx_memory_card;
struct psx_memory_card *psx_card_open(const char *import, const char *path);
void psx_card_close(struct psx_memory_card *card);
struct psx_peripheral *psx_card_peripheral(struct psx_memory_card *card);

#endif
