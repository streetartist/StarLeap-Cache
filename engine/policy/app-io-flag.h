#ifndef STARLEAP_APP_IO_FLAG_H
#define STARLEAP_APP_IO_FLAG_H

/* Only the lab backend may set this on validated, bounded app warm-up reads. */
#define STARLEAP_IO_APP_WARM (1ULL << 63)
/* A classified lab read may move an existing hit into an app class. */
#define STARLEAP_IO_APP_CLASS (1ULL << 62)

#endif
