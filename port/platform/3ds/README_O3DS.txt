Resident Evil Code: Veronica X - native port, original 3DS build
================================================================

Version 0.3.0, for the original 3DS, 3DS XL and 2DS.  EXPERIMENTAL: expect
slow motion.  On a New 3DS, use the regular release: it runs far better.

1. Put your own dump of the US PS2 disc (SLUS-20184) in this folder as a
   .iso or .bin (any file name), next to recvx_o3ds.3dsx:
       /3ds/recvx/recvx_o3ds.3dsx
       /3ds/recvx/RE code veronica.iso
2. Sound needs the 3DS's DSP firmware dump, /3ds/dspfirm.cdc (run the DSP1
   homebrew once to make it).  Without it the game runs silent.
3. Start "Resident Evil CVX (Old 3DS)" from the Homebrew Launcher.

Or install it on the HOME Menu (recvx_o3ds.cia, needs custom firmware with
FBI).  The HOME Menu app asks the system for more memory (the 80 MB
mode) than the Homebrew Launcher gives it, and spends it on a bigger
texture cache (20 MB instead of 7: fewer pauses and less pop-in):
   a. Do steps 1 and 2 above; the disc image stays in /3ds/recvx (the
      HOME Menu app uses the same folder, saves and settings).
   b. Copy recvx_o3ds.cia anywhere on the SD card (e.g. /cias/).
   c. In FBI: SD -> the folder -> recvx_o3ds.cia -> Install and delete CIA
      (or Install CIA).  It shows on the HOME Menu as its own app, apart
      from the New 3DS one.
   To remove it: System Settings -> Data Management -> Nintendo 3DS ->
   Software.

Differences from the New 3DS build: much less speed, a smaller texture
cache (more pauses and pop-in), no 3D slider, no "Check for updates", and
frame skip on by default.  To save time it also lights models with their
2 strongest lights (of up to 4), redraws the bottom screen every other
frame, lets frame skip skip up to 3 frames in a row in cutscenes, and has
the characters' shadows off by default (Settings -> Shadows turns them
on, at some cost in speed).  It shares this folder's saves and settings with
the New 3DS app; if settings.txt already sets frame skip, set it to ON in
Settings (the cog on the bottom screen).

Controls and the bottom screen are the same as the New 3DS build:
   D-pad / Circle Pad = move        C-stick = right stick
   A = Cross   B = Circle (run, back)   Y = Square   X = Triangle (map)
   L = L1   R = R1 (aim)   ZL = L2   ZR = R2   START   SELECT
   L + R + START + SELECT = quit

To report a problem, turn on Logging in Settings and send recvx_log.txt, or
a photo of the crash screen.

No game data is included.  You supply the disc image.
