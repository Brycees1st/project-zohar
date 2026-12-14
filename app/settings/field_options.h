/* Optional field conveniences shared by every game (Gameplay -> Field). */
#ifndef ZOHAR_APP_FIELD_OPTIONS_H
#define ZOHAR_APP_FIELD_OPTIONS_H

#include "zohar/zcfg.h"

struct FieldOptions {
    ZcfgOption *quick_heal = nullptr;          /* field.quick_heal: press R3 in the field to heal the party to max HP */
    ZcfgOption *quick_heal_priority = nullptr; /* field.quick_heal_priority: items or skills first */
    ZcfgOption *quick_heal_confirm = nullptr;  /* field.quick_heal_confirm: show confirmation dialog before healing */
    ZcfgOption *quick_heal_notice = nullptr;   /* field.quick_heal_notice: show the overlay notice after quick heal */
    ZcfgOption *fast_text = nullptr;           /* field.fast_text: press Confirm to finish revealing current text page */
};

void field_register_options(ZcfgRegistry *r, FieldOptions *out);

#endif
