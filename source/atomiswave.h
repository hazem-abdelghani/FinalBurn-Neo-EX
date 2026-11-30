/****************************************************************************
 *  FinalBurn Neo EX -- Win32 GUI frontend
 *  Copyright (c) 2026 Hazem Abdelghani
 *
 *  atomiswave.h -- the Sammy Atomiswave arcade sets (MAME set names) that the program hands to the Flycast libretro core
 *  (Plugins\flycast_libretro-64.dll) instead of FinalBurn Neo, which does not emulate that board. The names and titles are the
 *  ones Flycast's own set table has. tools/add_atomiswave.py reads this table to put the sets in games.bin (the game list).
 *
 *  AW(set, title, parent, genre, year, maker): parent is "" for a set of its own; genre is FinalBurn Neo's genre flags in hex
 *  (4 Scrolling Fighter, 8 Versus Fighter, 400000 Run 'n Gun, 0 not given); year, maker and genre are those of the list the program's author was given.
 ****************************************************************************/

#ifndef ATOMISWAVE_H
#define ATOMISWAVE_H

#define AW_SETS(AW) \
  AW("anmlbskt", "Animal Basket", "", "4200", "2005", "Moss / Sammy") \
  AW("anmlbskta", "Animal Basket (19 Jan 2005)", "anmlbskt", "4200", "2005", "Moss / Sammy") \
  AW("basschal", "Sega Bass Fishing Challenge (Ver. A)", "", "4000", "2009", "Sega Amusements USA") \
  AW("basschalo", "Sega Bass Fishing Challenge", "basschal", "4000", "2009", "Sega Amusements USA") \
  AW("blokpong", "Block Pong-Pong", "", "204000", "2005", "Moss / Sammy") \
  AW("claychal", "Sega Clay Challenge", "", "80000", "2008", "Sega Amusements USA") \
  AW("demofist", "Demolish Fist", "", "4", "2003", "Dimps / Sammy") \
  AW("dirtypig", "Dirty Pigskin Football", "", "C000", "2006", "Play Mechanix / Sammy USA") \
  AW("dolphin", "Dolphin Blue", "", "400800", "2003", "Sammy") \
  AW("fotns", "Fist Of The North Star", "", "8", "2005", "Arc System Works / Sega") \
  AW("ftspeed", "Faster Than Speed", "", "40000", "2004", "WOW Entertainment / Sammy") \
  AW("ggisuka", "Guilty Gear Isuka", "", "8", "2003", "Arc System Works / Sammy") \
  AW("ggx15", "Guilty Gear X ver. 1.5", "", "8", "2003", "Arc System Works / Sammy") \
  AW("kofnw", "The King of Fighters Neowave", "", "8", "2004", "SNK Playmore / Sammy") \
  AW("kofnwj", "The King of Fighters Neowave (Japan)", "kofnw", "8", "2004", "SNK Playmore / Sammy") \
  AW("kofxi", "The King of Fighters XI", "", "8", "2005", "SNK Playmore / Sega") \
  AW("kov7sprt", "Knights of Valour - The Seven Spirits", "", "4", "2003", "IGS / Sammy") \
  AW("maxspeed", "Maximum Speed", "", "40000", "2003", "SIMS / Sammy") \
  AW("mslug6", "Metal Slug 6", "", "400800", "2006", "SNK Playmore / Sega") \
  AW("ngbc", "NeoGeo Battle Coliseum", "", "8", "2005", "SNK Playmore / Sega") \
  AW("ngbcj", "NeoGeo Battle Coliseum (Japan)", "ngbc", "8", "2005", "SNK Playmore / Sega") \
  AW("rangrmsn", "Ranger Mission", "", "80000", "2004", "RIZ Inc. / Sammy") \
  AW("rumblef", "The Rumble Fish", "", "8", "2004", "Dimps / Sammy") \
  AW("rumblefp", "The Rumble Fish (prototype)", "rumblef", "8", "2004", "Dimps / Sammy") \
  AW("rumblef2", "The Rumble Fish 2", "", "8", "2005", "Dimps / Sega") \
  AW("rumblf2p", "The Rumble Fish 2 (prototype)", "rumblef2", "8", "2005", "Dimps / Sega") \
  AW("salmankt", "Net Select: Salaryman Kintaro", "", "20000", "2004", "Sammy") \
  AW("samsptk", "Samurai Shodown VI", "", "8", "2005", "SNK Playmore / Sega") \
  AW("sprtshot", "Sports Shooting USA", "", "80000", "2003", "Sammy USA") \
  AW("sushibar", "Sushi Bar", "", "1000", "Unreleased", "Sammy") \
  AW("vfurlong", "Net Select Horse Racing: Victory Furlong", "", "4000", "2005", "Sammy") \
  AW("waidrive", "WaiWai Drive", "", "40000", "2005", "Moss / Sammy") \
  AW("xtrmhunt", "Extreme Hunting", "", "80000", "2005", "Sammy USA") \
  AW("xtrmhnt2", "Extreme Hunting 2", "", "80000", "2006", "Sega Amusements USA")

/* The sets that are light gun games: Player 1 is a light gun for the run (and the program's crosshair shows over the picture), then back to normal. */
#define AW_GUN_SETS(G) G("rangrmsn") G("xtrmhunt") G("xtrmhnt2") G("sprtshot") G("claychal")

#define AW_HARDWARE "Sammy Atomiswave"

/* 1 when the set (a lower-case name, no extension) is an Atomiswave set. */
int fb_is_atomiswave(const char *set);

/* 1 when the set is an Atomiswave light gun game. */
int fb_aw_lightgun(const char *set);

#endif
