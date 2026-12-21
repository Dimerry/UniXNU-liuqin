# LiuqinIdentityEthernet

Minimal built-in `IOEthernetController` that publishes a stable, synthetic MAC
address for the liuqin macOS bring-up. It has no PHY or packet transport; it
exists so userspace sees a built-in Ethernet interface for network identity.

Licensed under BSD-2-Clause-Patent (see `LICENSE`). Not tested on hardware.
