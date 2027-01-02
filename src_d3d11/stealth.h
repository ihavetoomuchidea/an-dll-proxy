// Module hiding: unlinks this DLL from the PEB loader lists and erases its PE header
// from memory. Purpose: the game's packed (VMProtect) code and its anti-cheat enumerate
// loaded modules; a d3d11.dll inside the game directory that is not signed by Microsoft
// is an obvious flag. Unlinking defeats the common user-mode module-walk enumeration.
#pragma once

void StealthHide();
