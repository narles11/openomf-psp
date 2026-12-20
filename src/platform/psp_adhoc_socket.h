#ifndef PSP_ADHOC_SOCKET_H
#define PSP_ADHOC_SOCKET_H

// Runs ENet, and so the game's network play, over the PSP's ad hoc mode
// (console to console, with no router).
//
// The link step redirects ENet's socket functions here (-Wl,--wrap=...). While
// ad hoc is off, every call goes straight on to ENet's own function. While it
// is on, new sockets are ad hoc (PDP) sockets instead: they send datagrams to
// another console's wireless (MAC) address rather than to an IP address. Each
// console is given an address that looks like an IP address, made from the
// last four bytes of its MAC address, so the rest of the game needs no changes.
// "255.255.255.255" reaches every console in the ad hoc group.

#ifdef __PSP__

#include <stdbool.h>
#include <stdint.h>

// Turns the redirection on (with this console's MAC address) or off.
// Sockets made while it was on keep working until they are destroyed.
void psp_adhoc_socket_enable(bool on, const uint8_t own_mac[6]);

bool psp_adhoc_socket_enabled(void);

// This console's address as ENet sees it (network byte order), while enabled.
uint32_t psp_adhoc_socket_own_host(void);

#endif // __PSP__

#endif // PSP_ADHOC_SOCKET_H
