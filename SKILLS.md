This repository will contain an attempt to reverse engineer the Panda Touch display.

The info and specs are taken from https://neo.bttwiki.com/en/docs/panda-series/panda-touch/.

There is not much info out there, so this is a long shot.

The latest firmware file is panda_touch-v1.0.8.1.bin and en-GB.img and placed inside this repository.

Specification of the display are as follows

Processor	ESP32S3R8, dual-core 32-bit Xtensa LX7, up to 240 MHz
Memory	8 MB PSRAM, 16 MB flash
Screen size	5 inches
Resolution	800×480800×480 pixels
Viewing angle	Wide-angle IPS
Colors	16.7 million
Connectivity	2.4 GHz Wi-Fi (IEEE 802.11 b/g/n)
Operating temperature	00 to 60 ∘C60∘C
Operating current (fully charged)	0.6 A with the screen on, 0.2 A with the screen off
Operating current (charging)	1.25 A with the screen on (0.95 A after May 2024), 0.85 A with the screen off
Logic voltage	3.3 V
Built-in battery	Up to 30 minutes of portable use
Charging time	1.2 hours
Expansion ports	I2C for a temperature and humidity sensor, USB for reading .3mf files from a FAT32 USB drive

The panda touch software is described as in https://neo.bttwiki.com/en/docs/panda-series/panda-touch/panda-touch-firmware/

And the expansion module https://neo.bttwiki.com/en/docs/category/panda-touch-expansion-module/, more specifically a temperature sensor as described in https://neo.bttwiki.com/en/docs/panda-series/panda-touch/panda-touch-extra/panda-sense/ (or a compatible chip)

The panda touch hardware is described here https://neo.bttwiki.com/en/docs/panda-series/panda-touch/panda-touch-hardware/