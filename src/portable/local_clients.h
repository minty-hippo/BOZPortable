// BOZportable splitscreen: number of local players one game process can run. Retail PC BO1 was compiled with 1 (the
// console builds had 4); every per-local-player array and loop is sized from this.
#pragma once
#ifndef MAX_LOCAL_CLIENTS
#define MAX_LOCAL_CLIENTS 4
#endif
