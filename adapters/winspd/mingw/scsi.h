#ifndef STARLEAP_MINGW_SCSI_CONSTANTS_H
#define STARLEAP_MINGW_SCSI_CONSTANTS_H

/* The WinSpd public header needs only SCSISTAT_CHECK_CONDITION from the WDK
 * header. These are the SCSI status/sense constants used by this adapter. */
#define SCSISTAT_CHECK_CONDITION        0x02
#define SCSI_SENSE_NOT_READY            0x02
#define SCSI_SENSE_DATA_PROTECT         0x07
#define SCSI_SENSE_MEDIUM_ERROR         0x03
#define SCSI_SENSE_ILLEGAL_REQUEST      0x05
#define SCSI_ADSENSE_WRITE_ERROR        0x0c
#define SCSI_ADSENSE_UNRECOVERED_ERROR  0x11
#define SCSI_ADSENSE_ILLEGAL_BLOCK     0x21

/* Unused SCSI passthrough declarations in the WinSpd header take pointers. */
typedef union _CDB *PCDB;
typedef struct _INQUIRYDATA *PINQUIRYDATA;

#endif
