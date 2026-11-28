#!/usr/bin/env python3
"""Extracts a Bitsy HTML export into the files the PSP player loads.

Usage: extract.py <game.html> <outdir>
Writes <outdir>/game.bitsy (the game data) and <outdir>/font.txt (the game's font: the
DEFAULT_FONT named in the data, else Bitsy's built-in ascii_small, taken from the export itself).
Neither file is meant to be committed: game and font belong to their authors.
"""
import re, sys

src, outdir = sys.argv[1], sys.argv[2]
page = open(src, encoding='utf-8').read()

def script_block(attr_re):
	m = re.search(r'<script[^>]*' + attr_re + r'[^>]*>(.*?)</script>', page, re.S)
	return m.group(1) if m else None

game = script_block(r'id="exportedGameData"')
if game is None:
	sys.exit('no exportedGameData script in ' + src)
game = game[1:]  # the exported player does .text.slice(1)
open(f'{outdir}/game.bitsy', 'w', encoding='utf-8', newline='\n').write(game)

m = re.search(r'^DEFAULT_FONT (\S+)', game, re.M)
font_name = m.group(1) if m else 'ascii_small'
font = None
m = re.search(r'^FONT ' + re.escape(font_name) + r'\n.*?^END_FONT', game, re.M | re.S)  # embedded custom font
if m:
	font = m.group(0)
if font is None:
	font = script_block(r'id="' + re.escape(font_name) + '"')
if font is None:
	sys.exit('font ' + font_name + ' not found in ' + src)
open(f'{outdir}/font.txt', 'w', encoding='utf-8', newline='\n').write(font.lstrip('\n'))

counts = {k: len(re.findall(r'^' + k + ' ', game, re.M)) for k in ('ROOM', 'TIL', 'SPR', 'ITM', 'DLG', 'END', 'PAL')}
print(f'game.bitsy: {len(game)} bytes, title: {game.splitlines()[0]!r}, {counts}')
print(f'font.txt: {font_name}, {font.count(chr(10) + "CHAR ")} chars')
