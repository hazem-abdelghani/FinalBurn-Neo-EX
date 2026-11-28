/****************************************************************************
 *  FinalBurn Neo EX -- Win32 GUI frontend
 *  Copyright (c) 2026 Hazem Abdelghani
 *
 *  setcheck.h -- is a game set complete? FinalBurn Neo's arcade .dat (crcs.bin) lists the CRC-32 of every file of a set. The directory of a zip holds
 *  the CRC-32 of each file it contains, so a set can be checked without unpacking anything: every checksum must be found in the set's own zip or in
 *  the zips of its parent and BIOS sets (beside it, or in the System folder).
 ****************************************************************************/

#ifndef SETCHECK_H
#define SETCHECK_H

/* -1: not an arcade set of the .dat (not checked: console sets, other files, .7z), 1: complete, 0: files are missing (*missing says how many). */
int  setcheck_zip(const char *path, int *missing);

/* The audit of one set as text (state, missing files by checksum, missing parent / BIOS zips). */
void setcheck_audit(const char *path, char *out, int out_len);

/* Before a game starts: a parent or BIOS set kept in another game folder is linked (or copied) into System\fbneo, where the core looks for it. */
void setcheck_link_dependencies(const char *path);

/* Forget the zips read so far (before a scan: the files may have changed). */
void setcheck_reset(void);

#endif
