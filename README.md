
QLogic Fibre Channel HBAs support IP over Fibre Channel (RFC2625). However, they
no longer include this functionality in the linux drivers.

jimmyH took the last known QLogic drivers (8.01.07) and ported the IPoFC support
on top of the 8.07.00.34.12 drivers. This fork rebases onto the openSUSE 6.12
in-tree qla2xxx and fixes several bugs from the original code.

* Only supports qla24xx HBAs (ISP2432 — QLE2460/QLE2462, 4Gb)
* ISP2532 (8Gb) firmware does NOT support IP — see ipfc.md
* Tested on QLE2462 with point-to-point links
* Not tested with storage traffic on same link

## Status

**Working.** TCP sustains 1.42 Gbps with zero retransmissions on ISP2432
(firmware 8.07.00, kernel 6.18.9, single 4Gb port). See ipfc.md for full
test results.

## Bugs fixed (from jimmyH's original)

* Memory leak on unload: `scb_header` freed with `sizeof(packet_header)`
  instead of `PAGE_SIZE` (alloc/free size mismatch)
* Memory leak on unload: `kfree(dev)` instead of `free_netdev(dev)`
* NULL deref guard on dealloc path
* MTU bug: firmware treats configured MTU as max FC-IP frame size including
  the 24-byte LLC/SNAP header; Linux `dev->mtu` must be reduced by
  `sizeof(struct packet_header)` to prevent oversized frames that cause
  massive TCP retransmissions (the root cause of jimmyH's ~700 Mbps ceiling)

## Original README (jimmyH)

> This is work in progress, and will (probably) only ever support the use case I
> needed this for... (4gb FC HBAs are pretty cheap on ebay, much cheaper than 10gbe
> NICs, and easily supports longer distances)
>
> Update:
> I am now pretty sure there is an issue with the underlying firmware (7.01.00).
> Whenever we push the throughput above ~700mbit/s the receiver is reporting lots of
> frames being discarded. If I keep the throughput below this (eg using 'tc' to traffic
> shape) then I get no packet loss. In comparison I can get >3gbit/s disk bandwidth
> over the link, so it is not a physical issue.
> Since this is worse than gigabit ethernet, I'm abandoning this unless anyone has any
> bright ideas.


