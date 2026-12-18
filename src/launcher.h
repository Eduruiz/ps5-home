#pragma once

// The PS5 Home tile in the Media tab, which opens the page on
// 127.0.0.1:port in the console's browser. Put in at every start; one the
// user deleted from the console's home screen stays out until the page
// restores it.

void launcher_init(const char *data_dir, int port);

// At start: installs or checks the tile, or leaves it out when the user
// deleted it. Takes seconds: run it off the main thread.
void launcher_start(void);

// Whether the user deleted the tile from the home screen.
int launcher_deleted(void);

// Puts a deleted tile back, in a thread of its own.
void launcher_restore(void);
