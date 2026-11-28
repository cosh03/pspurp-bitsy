#!/usr/bin/env python3
"""Extracts a Bitsy HTML export into the files the PSP player loads.

Usage: extract.py <game.html> <outdir>
Writes <outdir>/game.bitsy (the game data) and <outdir>/font.txt (the game's font: the
DEFAULT_FONT named in the data, else Bitsy's built-in ascii_small, taken from the export itself).
If the page plays background music with an <audio autoplay> element (or new Audio("...")), the
referenced file is copied as <outdir>/music.mp3 (MP3 only; the PSP decodes it in hardware).
None of these files is meant to be committed: game, font and music belong to their authors.
"""
import os, re, shutil, sys

src_path, outdir = sys.argv[1], sys.argv[2]
page = open(src_path, encoding='utf-8').read()

def script_block(attr_re):
	m = re.search(r'<script[^>]*' + attr_re + r'[^>]*>(.*?)</script>', page, re.S)
	return m.group(1) if m else None

game = script_block(r'id="exportedGameData"')
if game is None:
	sys.exit('no exportedGameData script in ' + src_path)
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
	sys.exit('font ' + font_name + ' not found in ' + src_path)
open(f'{outdir}/font.txt', 'w', encoding='utf-8', newline='\n').write(font.lstrip('\n'))

counts = {k: len(re.findall(r'^' + k + ' ', game, re.M)) for k in ('ROOM', 'TIL', 'SPR', 'ITM', 'DLG', 'END', 'PAL')}
print(f'game.bitsy: {len(game)} bytes, title: {game.splitlines()[0]!r}, {counts}')
print(f'font.txt: {font_name}, {font.count(chr(10) + "CHAR ")} chars')

# background music outside Bitsy: <audio src="x.mp3" autoplay loop> / new Audio("x.mp3")
music = None
for m in re.finditer(r'<audio\b([^>]*)>', page, re.I):
	attrs = m.group(1)
	src = re.search(r'src\s*=\s*["\']([^"\']+)["\']', attrs)
	if src and re.search(r'\bautoplay\b', attrs, re.I):
		music = src.group(1)
		break
if music is None:
	m = re.search(r'new\s+Audio\(\s*["\']([^"\']+)["\']', page)
	if m:
		music = m.group(1)
if music:
	from urllib.parse import unquote
	path = os.path.join(os.path.dirname(os.path.abspath(src_path)), unquote(music))
	if not os.path.isfile(path):
		print(f'music: {music!r} referenced but not found next to the html')
	elif not path.lower().endswith('.mp3'):
		print(f'music: {music!r} is not an MP3 (convert it to MP3 for the PSP)')
	else:
		shutil.copyfile(path, f'{outdir}/music.mp3')
		print(f'music.mp3: {music} ({os.path.getsize(path)} bytes)')
