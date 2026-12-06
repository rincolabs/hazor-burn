/*
  grbl_interface.h - functions to link sim to GRBL app
    stepper interrupt is called

  Part of Grbl Simulator

  Copyright (c) 2015 Adam Shelly

  Grbl is free software: you can redistribute it and/or modify
  it under the terms of the GNU General Public License as published by
  the Free Software Foundation, either version 3 of the License, or
  (at your option) any later version.

  Grbl is distributed in the hope that it will be useful,
  but WITHOUT ANY WARRANTY; without even the implied warranty of
  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
  GNU General Public License for more details.

  You should have received a copy of the GNU General Public License
  along with Grbl.  If not, see <http://www.gnu.org/licenses/>.
*/

#include <stdbool.h>

void grbl_app_init(void);           //call to setup ISRs and local tracking vars
void grbl_per_tick(void);           //call per tick to print steps
void grbl_per_byte(void);           //call per incoming byte (simulator thread)
void grbl_print_recent_block(void); //print newest planned block (grbl thread)
void grbl_app_exit(void);           //call to shutdown cleanly

// HAZOR: what CMD_EXIT does, asked for directly instead of over the UART.
//
// The byte route needs a great deal to still be working: the simulated clock
// has to be running, the UART has to reach the byte, the firmware's receive
// buffer has to have room for it, and the ring ahead of it has to drain first.
// A shutdown must not depend on any of that -- the whole reason to force one is
// that something in there has stopped. This is the same pair of writes the
// UART's own realtime handler makes for CMD_EXIT (protocol.c), from the same
// kind of foreign thread, so it costs the firmware nothing extra in safety and
// removes every one of those preconditions.
//
// Call from the HOST thread. Returns false when there is nothing running to
// ask.
bool grbl_request_exit(void);
// True once grbl_enter() is in a state that can only unwind: the abort has been
// seen and the main loop is on its way out. Lets a forced stop tell "it is
// leaving" from "it never heard us".
bool grbl_is_leaving(void);
