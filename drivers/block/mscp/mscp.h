/* SPDX-License-Identifier: GPL-2.0 */
/*
 * DEC's Mass Storage Control Protocol, for disks (MSCP) and tapes (TMSCP):
 * the messages between a class driver and a controller, without the envelope
 * that the port puts around them.
 *
 * References: Mass Storage Control Protocol, version 2.4.0; Tape Mass Storage
 * Control Protocol, version 2.0.2.
 */
#ifndef _MSCP_H
#define _MSCP_H

#include <linux/build_bug.h>
#include <linux/stddef.h>
#include <linux/types.h>

/* Bytes of a command. Controllers read this many whatever the length says. */
#define MSCP_CMD_LEN		48
/* Bytes of an end message that this driver looks at */
#define MSCP_MSG_LEN		60

struct mscp_msg {
	__le32	ref;			/* command reference number */
	__le16	unit;
	__le16	seq;			/* of the last error log message */
	u8	opcode;
	u8	flags;			/* in end messages */
	union {
		__le16	modifiers;	/* in commands */
		__le16	status;		/* in end messages */
	};
	union {
		/* READ, WRITE, ERASE, WRITE TAPE MARK and their end messages */
		struct {
			__le32	count;		/* bytes */
			__le32	buffer;		/* bus address */
			__le32	buffer2[2];	/* rest of the descriptor */
			union {
				__le32	lbn;		/* disk */
				__le32	position;	/* tape, end: objects */
			};
			__le32	record;		/* tape, end: record size */
		} xfer;
		/* ABORT, GET COMMAND STATUS */
		struct {
			__le32	ref;
			__le32	left;		/* end */
		} other;
		/* SET CONTROLLER CHARACTERISTICS */
		struct {
			__le16	version;
			__le16	flags;
			__le16	timeout;	/* host's; end: controller's */
			u8	sw_version;	/* end */
			u8	hw_version;	/* end */
			__le32	time[2];	/* end: controller id */
			__le32	max_count;	/* end */
		} ctlr;
		/* ONLINE, SET UNIT CHARACTERISTICS, GET UNIT STATUS, attention */
		struct {
			__le16	multi_unit;	/* end */
			__le16	flags;
			__le32	reserved;
			__le32	id[2];		/* end */
			__le32	media;		/* end; command: parameters */
			union {
				/* disk */
				struct {
					__le16	shadow[2];
					union {
						/* ONLINE end */
						struct {
							__le32	size;	/* blocks */
							__le32	serial;
						};
						/* GET UNIT STATUS end */
						struct {
							__le16	track;
							__le16	group;
							__le16	cylinder;
							__le16	version;
						};
					};
				} disk;
				/* tape */
				struct {
					__le16	format;
					__le16	speed;
					/* ONLINE end */
					__le32	max_record;
					__le16	noise;
				} tape;
			};
		} info;
		/* REPOSITION */
		struct {
			__le32	records;	/* or objects */
			__le32	marks;
			__le32	reserved[2];
			__le32	position;	/* end */
		} pos;
		u8	raw[MSCP_MSG_LEN - 12];
	};
};

static_assert(sizeof(struct mscp_msg) == MSCP_MSG_LEN);
static_assert(offsetof(struct mscp_msg, status) == 10);
static_assert(offsetof(struct mscp_msg, xfer.lbn) == 28);
static_assert(offsetof(struct mscp_msg, xfer.record) == 32);
static_assert(offsetof(struct mscp_msg, other.left) == 16);
static_assert(offsetof(struct mscp_msg, ctlr.timeout) == 16);
static_assert(offsetof(struct mscp_msg, ctlr.max_count) == 28);
static_assert(offsetof(struct mscp_msg, info.media) == 28);
static_assert(offsetof(struct mscp_msg, info.disk.size) == 36);
static_assert(offsetof(struct mscp_msg, info.disk.serial) == 40);
static_assert(offsetof(struct mscp_msg, info.disk.cylinder) == 40);
static_assert(offsetof(struct mscp_msg, info.tape.max_record) == 36);
static_assert(offsetof(struct mscp_msg, pos.position) == 28);

/* Opcodes */
#define MSCP_OP_ABORT		1
#define MSCP_OP_GET_COMMAND	2
#define MSCP_OP_GET_UNIT	3
#define MSCP_OP_SET_CTLR	4
#define MSCP_OP_AVAILABLE	8
#define MSCP_OP_ONLINE		9
#define MSCP_OP_SET_UNIT	10
#define MSCP_OP_ERASE		18
#define MSCP_OP_FLUSH		19	/* tape */
#define MSCP_OP_ERASE_GAP	22	/* tape */
#define MSCP_OP_READ		33
#define MSCP_OP_WRITE		34
#define MSCP_OP_TAPE_MARK	36	/* tape */
#define MSCP_OP_REPOSITION	37	/* tape */
#define MSCP_OP_END		0x80	/* set in end messages */
/* Attention messages */
#define MSCP_OP_NOW_AVAILABLE	64
#define MSCP_OP_DUPLICATE_UNIT	65
#define MSCP_OP_ACCESS_PATH	66

/* Modifiers */
#define MSCP_MD_NEXT_UNIT	0x0001	/* GET UNIT STATUS */
#define MSCP_MD_REWIND		0x0002	/* REPOSITION */
#define MSCP_MD_OBJECTS		0x0004	/* REPOSITION */
#define MSCP_MD_REVERSE		0x0008	/* tape motion */
#define MSCP_MD_UNLOAD		0x0010	/* AVAILABLE, tape */
#define MSCP_MD_IMMEDIATE	0x0040	/* tape */
#define MSCP_MD_DETECT_LEOT	0x0080	/* REPOSITION */
#define MSCP_MD_CLEAR_EXCEPTION	0x2000	/* tape */

/* End message flags */
#define MSCP_EF_BAD_BLOCK	0x80	/* disk: first bad block is given */
#define MSCP_EF_ERROR_LOG	0x20
#define MSCP_EF_EXCEPTION	0x10
#define MSCP_EF_EOT		0x08	/* tape */
#define MSCP_EF_POSITION_LOST	0x04	/* tape */

/* Controller flags */
#define MSCP_CF_ATTENTION	0x0080
#define MSCP_CF_MISC_LOG	0x0040
#define MSCP_CF_THIS_LOG	0x0010

/* Unit flags */
#define MSCP_UF_REPLACE		0x8000	/* controller replaces bad blocks */
#define MSCP_UF_WP_HARDWARE	0x2000
#define MSCP_UF_WP_SOFTWARE	0x1000
#define MSCP_UF_WP_SAFETY	0x0100
#define MSCP_UF_REMOVABLE	0x0080
#define MSCP_UF_WP		(MSCP_UF_WP_HARDWARE | MSCP_UF_WP_SOFTWARE | \
				 MSCP_UF_WP_SAFETY)

/* Status: a code in the low 5 bits, and a subcode above */
#define MSCP_ST_MASK		0x1f
#define MSCP_ST_SUCCESS		0
#define MSCP_ST_COMMAND		1	/* invalid */
#define MSCP_ST_ABORTED		2
#define MSCP_ST_OFFLINE		3
#define MSCP_ST_AVAILABLE	4
#define MSCP_ST_MEDIA_FORMAT	5
#define MSCP_ST_PROTECTED	6
#define MSCP_ST_COMPARE		7
#define MSCP_ST_DATA		8
#define MSCP_ST_HOST_BUFFER	9
#define MSCP_ST_CONTROLLER	10
#define MSCP_ST_DRIVE		11
#define MSCP_ST_FORMATTER	12	/* tape */
#define MSCP_ST_BOT		13	/* tape */
#define MSCP_ST_TAPE_MARK	14	/* tape */
#define MSCP_ST_TRUNCATED	16	/* tape: record longer than buffer */
#define MSCP_ST_POSITION_LOST	17	/* tape */
#define MSCP_ST_EXCEPTION	18	/* tape */
#define MSCP_ST_LEOT		19	/* tape */
/* With subcode */
#define MSCP_ST_UNKNOWN_UNIT	0x0003
#define MSCP_ST_NO_VOLUME	0x0023
#define MSCP_ST_ALREADY		0x0100	/* ONLINE: it was already */
#define MSCP_ST_READ_ONLY_VOL	0x1000	/* ONLINE succeeded */
#define MSCP_ST_LONG_GAP	0x0008	/* tape: nothing recorded */

/* The unit of a media type identifier: "DU" and "RA81" for an RA81 */
static inline char *mscp_media_name(u32 media, char name[8])
{
	int i, n = 0;

	for (i = 17; i >= 7; i -= 5) {
		unsigned int c = (media >> i) & 31;

		if (c)
			name[n++] = '@' + c;
	}
	i = media & 127;
	if (i >= 100)
		name[n++] = '0' + i / 100;
	name[n++] = '0' + i / 10 % 10;
	name[n++] = '0' + i % 10;
	name[n] = 0;
	return name;
}

#endif /* _MSCP_H */
