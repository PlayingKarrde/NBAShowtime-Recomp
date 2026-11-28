// The game's CMOS image: audits, adjustments and player records, saved on its hard disk as
// CMOS1.FMT-CMOS3.FMT (see docs/disk-format.md, "Player records"). Used by online play to give
// every machine the same starting image with the host's adjustments and everyone's records.
#ifndef NBA_CMOS_IMAGE_H
#define NBA_CMOS_IMAGE_H

#include <stddef.h>
#include <stdint.h>

#define CMOS_IMAGE_SIZE 0x7FF0
#define CMOS_RECORD_SIZE 76
#define CMOS_RECORDS 350
#define CMOS_ADJ_OFFSET 0x0E48
#define CMOS_ADJ_SIZE 404 /* 100 adjustments + their cksum */

uint32_t cmos_cksum(const uint8_t* data, size_t n); /* POSIX cksum, as the BIOS computes it */

/* The image the game would boot from now: the first copy with a good checksum on the emulated
   disk (base image + overlay). Returns 0 on success. */
int cmos_read_disk(uint8_t* img);
/* Write the image (with checksums) to all three copies on the emulated disk's overlay. */
void cmos_write_disk(uint8_t* img);
/* The image in a saved disk overlay file (disk.bin), on top of the emulated disk's base image
   (call before the game has written to the disk). Returns 0 on success. */
int cmos_read_saved(const char* disk_bin, uint8_t* img);
/* Replace the three copies in a saved disk overlay file (creating it if needed). */
int cmos_write_saved(const char* disk_bin, uint8_t* img);

/* Player records. */
int cmos_record_in_use(const uint8_t* img, int slot);
int cmos_find_record(const uint8_t* img, const char* name, const char* pin); /* pin NULL = any; -1 = none */
void cmos_get_record(const uint8_t* img, int slot, uint8_t* rec);
void cmos_set_record(uint8_t* img, int slot, const uint8_t* rec); /* also its cksum */
/* Put a record in the first free slot, after removing others with the same name and PIN (only
   the first match is ever found). Returns the slot, -1 if full. */
int cmos_insert_record(uint8_t* img, const uint8_t* rec);
/* Copy another image's operator adjustments, except the ones that reset records at boot. */
void cmos_copy_adjustments(uint8_t* img, const uint8_t* adj /* CMOS_ADJ_SIZE bytes */);

#endif
