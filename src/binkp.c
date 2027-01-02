/******************************************************************
 * Binkp protocol implementation.
 ******************************************************************/
/*
 * $Id: binkp.c,v 1.20 2005/08/22 17:19:41 mitry Exp $
 *
 * $Log: binkp.c,v $
 * Revision 1.20  2005/08/22 17:19:41  mitry
 * Changed names of functions to more proper form
 *
 * Revision 1.19  2005/08/22 12:51:46  mitry
 * Fixed syntax error
 *
 * Revision 1.18  2005/08/21 03:51:56  mitry
 * Fixed stupid error
 *
 * Revision 1.17  2005/08/21 01:11:21  mitry
 * Added more explanations for session errors (I hope)
 *
 * Revision 1.16  2005/08/12 15:36:19  mitry
 * Changed gmtoff()
 *
 * Revision 1.15  2005/08/10 16:15:54  mitry
 * Changed time parsing logic on binkp session
 *
 * Revision 1.14  2005/08/03 11:34:11  mitry
 * Changed timeout handling
 *
 * Revision 1.13  2005/05/31 17:22:43  mitry
 * Added support for incoming FREQ on binkp/1.0
 *
 * Revision 1.12  2005/05/24 18:45:41  mitry
 * Do not use crypt if got M_OK non-secure
 *
 * Revision 1.11  2005/05/17 18:17:42  mitry
 * Removed system basename() usage.
 * Added qbasename() implementation.
 *
 * Revision 1.10  2005/05/16 13:13:20  mitry
 * Added more rubust message handling
 *
 * Revision 1.9  2005/05/06 20:16:58  mitry
 * Changed end-of-session detection
 *
 * Revision 1.8  2005/04/09 01:08:44  mitry
 * Removed doubling total mail size send to remote
 *
 * Revision 1.7  2005/04/07 12:58:13  mitry
 * Changed TIME parsing and format to send
 *
 * Revision 1.6  2005/03/28 15:07:46  mitry
 * New non-blocking version of binkp
 *
 * Revision 1.5  2005/02/25 16:27:05  mitry
 * Revert last change
 *
 * Revision 1.4  2005/02/21 16:33:42  mitry
 * Changed tty_hangedup to tty_online
 *
 */

#include "headers.h"
#include <limits.h>
#ifdef WITH_BINKP

#ifdef HAVE_SYS_SOCKET_H
#include <sys/socket.h>
#endif

#include "binkp.h"
#include "binlog.h"
#include "tty.h"
#include "tcp.h"
#include "crc.h"
#include "md5q.h"
#include "nodelist.h"


#define CRYPT(_x_) ( _x_->opt_cr == O_YES ? " (crypted)" : "" )

#define ERR_CLOSE(_x_) \
	if ( _x_->send_file )			\
		txclose( &txfd, FOP_ERROR );	\
	if ( _x_->recv_file )			\
		rxclose( &rxfd, FOP_ERROR );


#define xN(i) (n[i] - '0')
#define BP_VER(_x_) (_x_->ver_major * 100 + _x_->ver_minor)

static char *mess[] = {
    "NUL", "ADR", "PWD", "FILE", "OK", "EOB", "GOT",
    "ERR", "BSY", "GET", "SKIP", "RESERVED", "CHAT"
};

static BPS *bps = NULL;

static const char *month_names[] = {
    "Jan", "Feb", "Mar", "Apr", "May", "Jun",
    "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"
};

static const char *weekday_names[] = {
    "Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"
};

/* Used by handshake guards below; defined after the option parser. */
static int msgs(char id, char *str, ...);
static int binkp_recv_complete(BPS *bp, const char *tmp);


/*
 * Non-empty session password. Missing, empty and "-" (qico/binkd
 * "no password") are all "not set". Used when comparing passwords
 * across AKAs in one M_ADR.
 */
static int bp_pwd_set(const char *p)
{
	return ( p && *p && strcmp( p, "-" ) != 0 );
}


/*
 * Login commands (M_ADR / M_PWD / M_OK) are valid only while init is
 * set. After binkp_hsdone() a second M_PWD would re-run auth and
 * rebuild CRYPT keys; binkd rejects that (state != P_NULL).
 */
static int bp_login_ok(BPS *bp, const char *cmd)
{
	if ( bp->init )
		return 1;
	write_log( "Binkp: unexpected %s after handshake", cmd );
	binlog_set_result( "unexpected command" );
	msgs( BPM_ERR, "Protocol error" );
	bp->rc = S_FAILURE;
	return 0;
}


/*
 * File commands and their data are valid only after handshake.
 * Frames are processed in order, so a remote that sends M_OK then
 * M_FILE is accepted; M_FILE before password check is not.
 */
static int bp_xfer_ok(BPS *bp, const char *cmd)
{
	if ( !bp->init )
		return 1;
	write_log( "Binkp: unexpected %s during handshake", cmd );
	binlog_set_result( "unexpected command" );
	msgs( BPM_ERR, "Protocol error" );
	bp->rc = S_FAILURE;
	return 0;
}


/*
 * Copy a config string and recode the copy. recode_to_remote() writes
 * in place; passing cfgs() used to mutate station/sysop/place for the
 * rest of the process and double-encode the next session.
 */
static void recode_cfg_copy(char *dst, size_t dstsz, int cfgid)
{
	const char *s = cfgs( cfgid );

	if ( !s )
		s = "";
	xstrcpy( dst, s, dstsz );
	recode_to_remote( dst );
}


static int binkp_init(int to)
{
	char *p;

	if ( !bps ) {
		bps = xcalloc( sizeof( BPS ), 1 );
		if ( !bps ) {
			write_log("Can't allocate session data (bps)");
			return ERROR;
		}
	}

	bps->to = to;
	bps->rx_buf = (byte *) xcalloc( BP_BUFFER, 1 );
	bps->rx_ptr = 0;
	bps->rx_size = -1;
	bps->is_msg = -1;
	bps->ver_major = 1;
	bps->ver_minor = 0;

	bps->tx_buf = (byte *) xcalloc( BP_BUFFER, 1 );
	bps->tx_ptr = bps->tx_left = 0;

	bps->init = 1;
	bps->got_adr = 0;

	/*
	 * Config letters are the whole starting set. Clear first:
	 * OR-ing onto a session that already ran would keep a mode
	 * the config no longer asks for.
	 */
	bps->opt_nr = O_NO;
	bps->opt_nd = O_NO;
	bps->opt_md = O_NO;
	bps->opt_cr = O_NO;
	bps->opt_mb = O_NO;
	bps->opt_cht = O_NO;
	p = cfgs( CFG_BINKPOPT );
	if ( !p )
		p = "";
	for ( ; *p; p++ ) {
		int c;

		if ( *p == ' ' || *p == '\t' )
			continue;

		/* ASCII fold. tolower() depends on locale and is
		 * the wrong tool for a fixed set of config letters. */
		c = (unsigned char) *p;
		if ( c >= 'A' && c <= 'Z' )
			c = c - 'A' + 'a';

		switch ( c ) {
		case 'p':
			/*
			 * Require a CRAM-MD5 digest, and offer one.
			 * O_NEED without O_WANT would reject a clear
			 * password on an answer without ever sending
			 * the challenge the peer needs to build the
			 * digest. Both bits here, not a fall-through
			 * into 'm': the two letters must stay independent.
			 */
			bps->opt_md |= O_NEED | O_WANT;
			break;

		case 'm':
			/* Offer CRAM-MD5. A clear password is still
			 * accepted when the peer sends no digest. */
			bps->opt_md |= O_WANT;
			break;

		case 'c':
			/* We can crypt. The session turns it on only
			 * when the peer also sends CRYPT, the password
			 * matched, and the digest mode is on. */
			bps->opt_cr |= O_WE;
			break;

		case 'd':
			/*
			 * Request ND. FSP-1027 says ND implies NR: the
			 * caller sends OPT NR together with OPT ND, and
			 * a partial left by a dropped batch is resumed
			 * from the bytes the receiver already has.
			 * Without NR the next offer starts at offset 0
			 * and that partial cannot be used. The handshake
			 * still drops ND when the peer has neither ND
			 * nor NDA. This case must not fall through into
			 * 'r': that used to request NR and leave ND off.
			 */
			bps->opt_nd |= O_THEY;
			bps->opt_nr |= O_WANT;
			break;

		case 'r':
			/*
			 * Request non-reliable mode only when we place
			 * the call. An answer does not advertise NR
			 * from this letter; the caller's OPT NR is
			 * what enables it.
			 */
			if ( to )
				bps->opt_nr |= O_WANT;
			break;

		case 'b':
			/* Advertise multi-batch. A peer at binkp/1.1
			 * still gets MB in the handshake even without
			 * this letter; the letter is the advertisement. */
			bps->opt_mb |= O_WANT;
			break;

		case 't':
			/* Advertise chat. Chat runs only when the peer
			 * also sends OPT CHAT. */
			bps->opt_cht |= O_WANT;
			break;

		default:
			write_log( "Binkp: unknown binkpopt: '%c'", *p );
			break;
		}
	}

	if ( !to && !tcp_setsockopts( tty_fd ))
		return ERROR;

	bps->MD_chal = NULL;

	return OK;
}


static void binkp_deinit(void)
{
	int i;

	xfree( bps->tx_buf );
	xfree( bps->rx_buf );
	xfree( bps->MD_chal );
	xfree( bps->rfname );
	xfree( bps->rftime );
	for( i = 0; i < bps->nmsgs; i++ )
		if ( bps->mqueue[i].msg )
			xfree( bps->mqueue[i].msg );
	xfree( bps->mqueue );

	rxpark_drop();
	xfree( bps->ostatus.bp.name );
	xfree( bps );
}


static void mkheader(byte *buf, word l)
{
	buf[0] = (byte) (( l >> 8 ) & 0xff);
	buf[1] = (byte) (l & 0xff);
}


static int msgs(char id, char *str, ...)
{
	va_list	args;
	size_t	len;
	char	msg_body[513] = {0};

	if ( str ) {
		va_start( args, str );
		vsnprintf( msg_body, 512, str, args );
		va_end( args );
	}

	len = strlen( msg_body ) + 1;

	DEBUG(('B',1,"send msg %s '%s'", mess[(int) id], msg_body));

	bps->mqueue = xrealloc( bps->mqueue, sizeof( BPMSG ) * ( bps->nmsgs + 1 ));
	bps->mqueue[bps->nmsgs].id = id;
	bps->mqueue[bps->nmsgs].len = len;
	bps->mqueue[bps->nmsgs].msg = xmalloc( len + BLK_HDR_SIZE + 1 );

	mkheader( bps->mqueue[bps->nmsgs].msg, len | 0x8000);
	bps->mqueue[bps->nmsgs].msg[2] = (byte) id;
	xstrcpy( (char *) (bps->mqueue[bps->nmsgs].msg + 3), msg_body, len );
	bps->mqueue[bps->nmsgs].len += BLK_HDR_SIZE;

	if ( bps->opt_cr == O_YES )
		encrypt_buf( (void *) bps->mqueue[bps->nmsgs].msg,
			bps->mqueue[bps->nmsgs].len, bps->keys_out );

	bps->nmsgs++;
	bps->mib++;

	return 1;
}


/*
 * Last positive time a 32-bit long reads back: 2038-01-19 03:14:07 UTC.
 * strtoul() of a larger token becomes -1, and binkd rejects the reply.
 */
#define BINKP_TIME_MAX 2147483647ULL

/* Last time ext4 stores: 2446-05-10 22:38:55 UTC. */
#define BINKP_TIME_DISK_MAX 15032385535ULL


/* Unsigned decimal. Rejects junk and a value past 2^64-1. */
static int binkp_dec_u64(const char *s, unsigned long long *out)
{
	unsigned long long v = 0;

	if ( !s || !*s )
		return 0;

	for ( ; *s; s++ ) {
		unsigned d;

		if ( *s < '0' || *s > '9' )
			return 0;
		d = (unsigned) ( *s - '0' );
		if ( v > (~0ULL) / 10 )
			return 0;
		v *= 10;
		if ( v > ~0ULL - d )
			return 0;
		v += d;
	}

	*out = v;
	return 1;
}


/*
 * Size or offset for a file this mailer can count.
 *
 * pfile_t.ftot and the receive position are ints, so a value past
 * INT_MAX would wrap and M_GOT could fire early. Digits only, no
 * sign, except the NR resume request: M_FILE offset "-1" asks the
 * receiver where to continue. Returns 1, or 0 when the token is
 * empty, not decimal, or too big.
 */
static int binkp_dec_counter(const char *s, long *out, int allow_resume)
{
	unsigned long long v;

	if ( allow_resume && s && strcmp( s, "-1" ) == 0 ) {
		*out = -1;
		return 1;
	}
	if ( !binkp_dec_u64( s, &v ))
		return 0;
	if ( v > (unsigned long long) INT_MAX )
		return 0;
	*out = (long) v;
	return 1;
}


/* Decimal digits. Old printf has no %llu. */
static void binkp_put_u64(char *dst, size_t n, unsigned long long v)
{
	char rev[20];
	int i = 0, k;

	if ( n == 0 )
		return;

	do {
		rev[i++] = (char) ( '0' + (int) ( v % 10 ));
		v /= 10;
	} while ( v && i < (int) sizeof( rev ));

	k = 0;
	while ( i > 0 && (size_t) k + 1 < n )
		dst[k++] = rev[--i];
	dst[k] = '\0';
}


/* Decimal of a time_t, with a leading '-' when it is negative. */
static void binkp_put_time(char *dst, size_t n, time_t t)
{
	unsigned long long mag;

	if ( n == 0 )
		return;
	if ( t >= 0 ) {
		binkp_put_u64( dst, n, (unsigned long long) t );
		return;
	}

	/*
	 * A negative value converted to unsigned long long is
	 * 2^64 minus its magnitude, including the most negative time_t.
	 */
	mag = 0ULL - (unsigned long long) t;
	if ( n < 2 ) {
		dst[0] = '\0';
		return;
	}
	dst[0] = '-';
	binkp_put_u64( dst + 1, n - 1, mag );
}


/*
 * FTS-1026 allows only zero or a positive unixtime. A date before
 * 1970 is sent as 0, the same value on every retry, so a resumed
 * transfer still matches. The file on disk is not rewritten.
 */
static void binkp_clip_send_time(void)
{
	char *path;

	if ( sendf.mtime >= 0 )
		return;

	path = ( bps && bps->oflist ) ? bps->oflist->tosend : NULL;
	write_log( "Binkp: %s timestamp is before 1970, sending 0",
		path ? path : "file" );
	sendf.mtime = 0;
}


/* Non-negative time that fits in time_t and on ext4. */
static int binkp_time_keep_u(unsigned long long uv)
{
	if ( uv > BINKP_TIME_DISK_MAX )
		return 0;
	if ( sizeof( time_t ) < 8 && uv > BINKP_TIME_MAX )
		return 0;
	return 1;
}


/*
 * Magnitude of a negative time_t. One past the largest positive
 * time_t is the most negative value and still fits.
 */
static int binkp_time_set_neg(unsigned long long mag, time_t *out)
{
	if ( mag == 0 )
		return 0;
	if ( sizeof( time_t ) < 8 ) {
		if ( mag > BINKP_TIME_MAX + 1 )
			return 0;
	} else if ( mag > ( ~0ULL >> 1 ) + 1 )
		return 0;

	*out = (time_t) ( -1 ) - (time_t) ( mag - 1 );
	return 1;
}


/*
 * Time named by a BinkP token. A leading '-' is that negative time.
 * A number past 2^63-1 is the same time printed unsigned: binkd casts
 * time_t to uintmax_t, so 18446744073503126219 is -206425397.
 * Returns 0 when the token is empty, not decimal, or not a time_t.
 */
static int binkp_read_time(const char *token, time_t *out)
{
	unsigned long long uv, mag;
	int neg = 0;

	if ( !token || !*token )
		return 0;
	if ( token[0] == '-' ) {
		neg = 1;
		token++;
	}
	if ( !binkp_dec_u64( token, &uv ))
		return 0;

	if ( !neg && uv > ( ~0ULL >> 1 )) {
		mag = 0ULL - uv;
		return binkp_time_set_neg( mag, out );
	}
	if ( neg )
		return binkp_time_set_neg( uv, out );
	if ( !binkp_time_keep_u( uv ))
		return 0;

	*out = (time_t) uv;
	return 1;
}


/*
 * Token to send back, and the mtime to store. The signed spelling is
 * what binkd compares. A token that is not a time_t is echoed as
 * received and the file is stamped with the current time.
 */
static char *binkp_reply_time(const char *token, time_t *local)
{
	char buf[32];
	time_t parsed, now;

	now = time( NULL );
	if ( now < 0 )
		now = (time_t) 0;
	*local = now;

	if ( binkp_read_time( token, &parsed )) {
		*local = parsed;

		/* Echo a signed token unchanged: rebuilding it can differ. */
		if ( parsed < 0 && token[0] == '-' )
			return xstrdup( token );

		binkp_put_time( buf, sizeof( buf ), parsed );
		if ( parsed < 0 )
			write_log( "Binkp: file time %s is before 1970, answering %s",
				token, buf );
		return xstrdup( buf );
	}

	if ( !token || !*token ) {
		write_log( "Binkp: empty file time, storing the current time" );
		binkp_put_time( buf, sizeof( buf ), *local );
		return xstrdup( buf );
	}

	write_log( "Binkp: file time \"%s\" is not usable, echoing it and storing the current time",
		token );
	return xstrdup( token );
}


/*
 * Split an M_FILE / M_GET / M_GOT argument list.
 *
 * Returns 1 when the fields are present and the size (and offset,
 * when requested) fit in the receive counter. Returns 0 when the
 * list is missing a field: the caller aborts, there is no file to
 * name. Returns -1 when a number is junk or does not fit. The name
 * and the original size and time tokens are still set, so the caller
 * can skip that file and keep the session. allow_resume permits the
 * M_FILE offset "-1" and nothing else negative.
 */
static int file_parse(void *s, char **fn, long *sz, time_t *tm, char **time_tok,
	long *offs, char **size_tok, int allow_resume)
{
	char *n = (char *) s, *name, *size, *time, *off = NULL;
	long size_n, off_n;

	DEBUG(('B',4,"pars: in '%s'",n));
	name = strsep( &n, " " );
	size = strsep( &n, " " );
	time = strsep( &n, " " );

	if ( offs )
		off = strsep( &n, " " );

	DEBUG(('B',4,"pars: name=%s, size=%s, time=%s, offs=%s",
		name, size, time, off));
	if ( !( name && size && time && ( !offs || off )))
		return 0;

	*fn = name;
	if ( time_tok )
		*time_tok = time;
	if ( size_tok )
		*size_tok = size;

	if ( !binkp_dec_counter( size, &size_n, 0 ))
		return -1;
	*sz = size_n;
	/* binkp_read_time() accepts the unsigned spelling of a negative time. */
	if ( tm && !binkp_read_time( time, tm ))
		*tm = (time_t) atol( time );
	if ( offs ) {
		if ( !binkp_dec_counter( off, &off_n, allow_resume ))
			return -1;
		*offs = off_n;
	}
	DEBUG(('B',3,"pars: name=%s, size=%lu, time=%s, offs=%ld",
		*fn, *sz, time, offs ? *offs : -3l ));
	return 1;
}


int binkp_devfree(void)
{
	return ( bps->opt_cht == O_YES );
}


int binkp_devsend(byte *str, word len)
{
	if ( bps->opt_cht == O_YES ) {
		msgs( BPM_CHAT, "%s", (char *) str );
		return 1;
	}
	return 0;
}


static void binkp_devrecv(byte *data)
{
    c_devrecv( data, strlen( (char *) data ) + 1 );
}


/*
 * Process M_NUL commands
 */
static int M_nul(BPS *bp, byte *arg)
{
	char *n;
	char *buf = (char *) arg;

	DEBUG(('B',3,"NUL: %s", buf));

	recode_to_local( buf );

	if ( !strncmp( buf, "SYS ", 4 ))
		restrcpy( &rnode->name, skip_blanks( buf + 4 ));
	else if( !strncmp( buf, "ZYZ ", 4 ))
		restrcpy( &rnode->sysop, skip_blanks( buf + 4 ));
	else if( !strncmp( buf, "LOC ", 4 ))
		restrcpy( &rnode->place, skip_blanks( buf + 4 ));
	else if( !strncmp( buf, "NDL ", 4 )) {
		long spd = atol( skip_blanks( buf + 4 ));
		char *comma = strchr( buf + 4, ',' );

		restrcpy( &rnode->flags, comma ? comma + 1 : NULL );

		if ( spd >= 300 )
			rnode->speed = spd;
		else {
			comma = skip_blanks( buf + 4 );
			while( comma && *comma && isdigit( xuchar( *comma )))
				comma++;
			if ( !comma || !*comma )
				rnode->speed = TCP_SPEED;
			else if ( tolower( xuchar( *comma )) == 'k' )
				rnode->speed = spd * 1024;
			else if ( tolower( xuchar( *comma )) == 'm' )
				rnode->speed = spd * 1024 * 1024;
			else
				rnode->speed = TCP_SPEED;
		}
	} else if( !strncmp( buf, "TIME ", 5 )) {
		long		gmt = 0;
		size_t		len = strlen( buf + 5 );
		struct tm	tt;
		time_t		ti, TZOFFSET;

		ti = time( NULL );
		TZOFFSET = gmtoff( ti );
		memcpy( &tt, localtime( &ti ), sizeof( struct tm ));

#define BMALTL ((size_t)((byte *) buf - (byte *) arg ) < len )

		buf = skip_blanks( buf + 5 );

		if ( isalpha( xuchar( *buf )))			/* Skip day of week name "Mon, " */
			buf = skip_blanks( buf + 5 );

		DEBUG(('B',9,"1..... buf '%s'", buf));
		if ( BMALTL && isdigit( xuchar( *buf )) && ( isdigit( xuchar( buf[1] )) || isspace( xuchar( buf[1] )))) {
			tt.tm_mday = atoi( buf );
			buf = skip_blanks( buf + 2 );

			DEBUG(('B',9,"2..... buf '%s'", buf));
			if ( BMALTL && isalpha( xuchar( *buf ))) {
				buf[3] = '\0';
				for( gmt = 0; gmt < 12; gmt++ ) {
					if ( !strncasecmp( month_names[gmt], buf, 3 )) {
						tt.tm_mon = gmt;
						break;
					}
				}

				DEBUG(('B',9,"3..... gmt %ld, buf '%s'", gmt, buf + 4));
				if ( gmt < 12 ) {
					buf = skip_blanks( buf + 4 );

					DEBUG(('B',9,"4..... buf '%s'", buf));
					if ( BMALTL && isdigit( xuchar( *buf ))) {
						gmt = atol( buf );
						if ( errno != ERANGE ) {
							if ( gmt > 1900 )
								tt.tm_year = (int) (gmt - 1900);
							else if ( gmt < 50 )
								tt.tm_year = (int) (gmt + 100);
							else
								tt.tm_year = (int) gmt;

							DEBUG(('B',9,"5..... gmt %ld", gmt));
							gmt = 0;
							n = strchr( buf , ':' ) - 2;
							if ( n ) {
								if ( *n == ' ' )
									n++;

								DEBUG(('B',9,"6..... n '%s'", n));
								tt.tm_hour = atoi( n );

								n = strchr( buf , ':' ) + 1;
								DEBUG(('B',9,"7..... n '%s'", n));
								if ( n ) {
									tt.tm_min = atoi( n );
									n += 2;
									DEBUG(('B',9,"8..... n '%s'", n));
									if ( *n == ':' ) {
										tt.tm_sec = atoi( n + 1 );
										n++;
									}

									DEBUG(('B',9,"9..... n '%s'", n));
									while( *n && *n++ != ' ' );

									DEBUG(('B',9,"A..... n '%s'", n));
									if ( *n && isdigit( xuchar( n[1] )) && isdigit( xuchar( n[2] ))
										&& isdigit( xuchar( n[3] )) && isdigit( xuchar( n[4] )))
									{
										gmt = ((xN(1) * 10 + xN(2)) * 60 + (xN(3) * 10 + xN(4))) * 60;
										if ( *n == '-' )
											gmt = -gmt;
									} else if ( !strncmp( n, "GMT", 3 ) || !strncmp( n, "UT", 2 )) {
										gmt = -TZOFFSET;
									}
								}
							}
						}
					}
				} else
					gmt = 0;
			}
		}
#undef BMALTL

		DEBUG(('B',9,"gmt %ld", gmt));
		tt.tm_sec += ( TZOFFSET - gmt );
		rnode->time = mktime( &tt ) + gmt;

	} else if( !strncmp( buf, "VER ", 4 )) {
		char *min;
		restrcpy( &rnode->mailer, skip_blanks( buf + 4 ));
		if (( n = strstr( buf, BP_PROT "/" )) && ( min = strchr( n, '.' )) && ( min - n > 6 )) {
			bp->ver_major = atoi( n + 6 );
			bp->ver_minor = atoi( min + 1 );
		} else {
			write_log("Binkp: got bad VER message: %s", buf );
		}
		if ( BP_VER( bp ) <= 100 )
			bp->delay_eob = 1;
	} else if ( !strncmp( buf, "TRF ", 4 )) {
		n = skip_blanks( buf + 4 );
		if ( n && *n && isdigit( xuchar( *n ))) {
			rnode->netmail = atoi( n );
			n = skip_blanks( strchr( n, ' ' ));
			if ( n && *n && isdigit( xuchar( *n )))
				rnode->files = atoi( n );
		}
		if ( rnode->netmail + rnode->files )
			bp->delay_eob = 1;
	} else if( !strncmp( buf, "FREQ", 4 )) {
		bp->delay_eob = 1;
	} else if( !strncmp( buf, "PHN ", 4 )) {
		restrcpy( &rnode->phone, skip_blanks( buf + 4 ));
	} else if ( !strncmp( buf, "OPM ", 4 )) {
		write_log( "Message for operator: %s", skip_blanks( buf + 4 ));
	} else if ( !strncmp( buf, "OPT ", 4 )) {
		char *p;

		n = skip_blanks( buf + 4 );
		while( n && ( p = strsep( &n, " " ))) {
			if ( !strcmp( p, "NR" ))
				bp->opt_nr |= O_WE;
			else if ( !strcmp( p, "MB" ))
				bp->opt_mb |= O_WE;
			else if( !strcmp( p, "ND" ))
				bp->opt_nd |= O_WE;
			else if( !strcmp( p, "NDA" ))
				bp->opt_nd |= O_EXT;
			else if( !strcmp( p, "CHAT" ))
				bp->opt_cht |= O_WE;
			else if( !strcmp( p, "CRYPT" ))
				bp->opt_cr |= O_THEY;
			else if( !strncmp( p, "CRAM-MD5-", 9 ) && bp->to && bp->opt_md ) {
				if ( strlen( p + 9 ) > 64 )
					write_log( "Binkp: got too long challenge string" );
				else {
					DEBUG(('B',2,"Remote requests MD mode"));
					xfree( bp->MD_chal );
					bp->MD_chal = md5_challenge((unsigned char *) p );
					if ( bp->MD_chal )
						bp->opt_md |= O_THEY;
				}
				if (( bp->opt_md & ( O_THEY | O_WANT )) == ( O_THEY | O_WANT ))
					bp->opt_md = O_YES;
			} else /* if ( strcmp( p, "GZ" ) || strcmp( p, "BZ2" ) || strcmp( p, "EXTCMD" )) */ {
				DEBUG(('B',2,"got unsupported option '%s'",p));
			}
		}
	} else
		write_log( "Binkp: got unknown NUL: \"%s\"", buf );

	return 1;
}


/*
 * Process M_ADR command
 */
static int M_adr(BPS *bp, byte *arg)
{
	char		*buf = skip_blanks((char *) arg );
	char		*rem_aka, *rem_pwd = NULL;
	char		*adr_owned = NULL;
	FTNADDR_T	( fa );
	falist_t	*our_addrs = cfgal( CFG_ADDRESS );
	falist_t	*held;
	int		rc = 0;
    
	DEBUG(('B',3,"ADR: %s", buf));

	if ( !bp_login_ok( bp, "M_ADR" ))
		return 0;
	if ( bp->got_adr ) {
		write_log( "Binkp: unexpected second M_ADR" );
		binlog_set_result( "unexpected command" );
		msgs( BPM_ERR, "Protocol error" );
		bp->rc = S_FAILURE;
		return 0;
	}

	/* binkd-compatible shared-AKA adjustment of remote ADR */
	adr_owned = share_adr_adjust( buf );
	buf = adr_owned;

	falist_kill( &rnode->addrs );
	totalm = totalf = 0;

	while(( rem_aka = strsep( &buf, " " ))) {
		DEBUG(('B',4,"parsing: %s", rem_aka));
		if ( !*rem_aka )
			continue;
		if ( parseftnaddr( rem_aka, &fa, NULL, 0 )) {
			if ( has_addr( &fa, our_addrs )) {
				/*
				 * Recorded so the log can name it, not locked.
				 * Session end then leaves any busy file alone.
				 */
				falist_add( &rnode->addrs, &fa );
				log_rinfo( rnode );
				write_log( "Remote has our aka %s", ftnaddrtoa( &fa ));
				binlog_set_result( "remote has our aka" );
				msgs( BPM_ERR, "Sorry, you have one of my akas");
				bp->rc = S_FAILURE;
				xfree( adr_owned );
				return 0;
			}

			/* Search for duplicated remote akas */
			if ( !falist_find( rnode->addrs, &fa )) {
				char *aka_pwd = findpwd( &fa );

				/*
				 * Same rule as binkd: every presented AKA with a
				 * real password must share one secret. A mix of
				 * one passworded AKA and open AKAs is allowed.
				 * Check before lock so a rejected address is not
				 * held busy.
				 */
				if ( !bp->to ) {
					if ( bp_pwd_set( aka_pwd )) {
						if ( !bp_pwd_set( rem_pwd ))
							rem_pwd = aka_pwd;
						else if ( strcmp( rem_pwd, aka_pwd ) != 0 ) {
							log_rinfo( rnode );
							write_log( "inconsistent pwd settings for this node" );
							binlog_set_result( "bad password" );
							msgs( BPM_ERR, "Bad password" );
							bp->rc = S_FAILURE;
							xfree( adr_owned );
							return 0;
						}
					}
				} else {
					char *call_pwd = findpwd( bp->remaddr );

					if ( bp_pwd_set( aka_pwd ) && bp_pwd_set( call_pwd )
						&& strcmp( aka_pwd, call_pwd ) != 0 )
					{
						write_log( "inconsistent pwd settings for this node, aka %s dropped",
							ftnaddrtoa( &fa ));
						continue;
					}
				}

				if ( outbound_locknode( &fa, LCK_s )) {
                    
					DEBUG(('B',4,"locked: %s", rem_aka));

					rc++;
					held = falist_add( &rnode->addrs, &fa );
					/*
					 * falist_add copies the address and clears
					 * locked. Session end unlocks the list node,
					 * including a shared AKA added to this same
					 * list, so the busy files move onto that node.
					 */
					held->addr.locked = fa.locked;
					fa.locked = 0;
					makeflist( &fl, &fa, bp->to );

					DEBUG(('B',4,"totalm: %lu, totalf: %lu", totalm, totalf));

				} else {
					char *rpwd = findpwd( &fa );

					write_log( "Can't lock outbound for %s", ftnaddrtoa( &fa ));
					/*
					 * Inbound only, same as binkd. The caller listed
					 * an aka we have a real password for, and that
					 * aka is already busy. Continuing on the other
					 * akas would finish without it, and the caller
					 * would treat the session as done. Tell them to
					 * call again. "-" is "no password".
					 * On our own call the busy file is local: skip
					 * this aka and keep the session for the rest.
					 * Mail for the busy aka stays outbound.
					 * The address is not added, so its busy file
					 * stays with whoever created it.
					 */
					if ( !bp->to && rpwd && *rpwd && strcmp( rpwd, "-" ) != 0 ) {
						log_rinfo( rnode );
						write_log( "Secure aka %s is busy", ftnaddrtoa( &fa ));
						binlog_set_result( "busy" );
						msgs( BPM_BSY, "Secure aka %s is busy", ftnaddrtoa( &fa ));
						bp->rc = S_BUSY;
						xfree( adr_owned );
						return 0;
					}
				}
			} else
				DEBUG(('B',4,"removed duplicated aka: %s", rem_aka));
		} else {
			log_rinfo( rnode );
			write_log( "Remote sent bad address %s", rem_aka );
			binlog_set_result( "bad address" );
			msgs( BPM_ERR, "Bad address %s", rem_aka );
			bp->rc = S_FAILURE;
			xfree( adr_owned );
			return 0;
		}
	}

	xfree( adr_owned );

	if ( rc == 0 ) {
		log_rinfo( rnode );
		msgs( BPM_BSY, "All akas are busy" );
		binlog_set_result( "busy" );
		bp->rc = ( bp->to ? S_REDIAL | S_ADDTRY : S_BUSY );
		return 0;
	}

	if ( bp->to ) {
		if ( !has_addr( bp->remaddr, rnode->addrs )) {
			log_rinfo( rnode );
			write_log( "called %s, but remote has no such AKA",
				ftnaddrtoa( bp->remaddr ));
			binlog_set_result( "wrong system" );
			msgs( BPM_ERR, "Sorry, you are not who I need" );
			bp->rc = S_FAILURE|S_ADDTRY;
			return 0;
		}

		msgs( BPM_NUL, "TRF %lu %lu", totalm, totalf );

		DEBUG(('B',3,"state: sendpwd"));

		rem_pwd = findpwd( bp->remaddr );
			
		if ( rem_pwd == NULL )
			rem_pwd = "-";

		if ( bp->MD_chal ) {
			char *dig = md5_digest( rem_pwd, bp->MD_chal );

			if ( dig == NULL ) {
				msgs( BPM_ERR, "Can't build digest" );
				binlog_set_result( "bad password" );
				bp->rc = S_REDIAL | S_ADDTRY;
				return 0;
			} else
				msgs( BPM_PWD, "CRAM-MD5-%s", dig );
			xfree( dig );
		} else if ( bp->opt_md & O_NEED ) {
			/*
			 * binkpopt 'p' forces a digest on our call as well as
			 * on an answer. O_YES is only set after a challenge
			 * has been stored, so testing it here never fired and
			 * the password went out in clear. Same refusal the
			 * answering side already sends.
			 */
			log_rinfo( rnode );
			write_log( "Remote does not support MD5" );
			binlog_set_result( "no MD5" );
			msgs( BPM_ERR, "You must support MD5" );
			bp->rc = S_FAILURE | S_ADDTRY;
			return 0;
		} else
			msgs( BPM_PWD, "%s", rem_pwd );
	} else if ( rem_pwd == NULL )
		rem_pwd = "-";

	restrcpy( &rnode->pwd, rem_pwd );
	/*
	 * Outbound: O_PWD means we sent a real password. M_OK "non-secure"
	 * clears it. Inbound leaves the bit off. M_PWD sets it only after
	 * the secret matches, so a rejected guess is not a protected
	 * session. The reject itself uses rnode->pwd (binkd expected_pwd),
	 * not this bit.
	 */
	if ( bp->to && strcmp( rnode->pwd, "-" ) != 0 )
		rnode->options |= O_PWD;
	else
		rnode->options &= ~O_PWD;

	bp->got_adr = 1;
	return 1;
}


/*
 * Queue M_ERR and mark the session failed. The frame is plaintext
 * unless the caller has already turned crypt on: msgs() encrypts
 * when opt_cr is O_YES. binkpsession() flkills the file list; this
 * does not, so a REQ is not unlinked and FLO lines stay unmarked.
 *
 * Outbound uses S_BUSY for the same reason as EMSI: S_REDIAL would
 * let failpolls schedule another call, S_FAILURE would mark the
 * node undialable. Inbound S_FAILURE just stops the answerer.
 */
static void binkp_abort(BPS *bp, const char *why)
{
	log_rinfo( rnode );
	write_log( "session refused by abortsession: %s", why );
	binlog_set_result( "refused by abortsession" );
	rnode->starttime = time( NULL );
	msgs( BPM_ERR, "%s", why );
	bp->rc = bp->to ? S_BUSY : S_FAILURE;
}


/*
 * Set O_LST from listedfrom and needalllisted. Inbound calls this
 * from M_pwd before abortsession. Outbound calls it from hsdone,
 * which is the first point where the remote address list is final.
 * binkplisted no skips the check, so BinkP stays unlisted.
 */
static void binkp_mark_listed(void)
{
	if ( cfgi( CFG_BINKPLISTED ) && addrs_listed( rnode->addrs ))
		rnode->options |= O_LST;
}

/*
 * Inbound, once the caller's OPT has been seen and before we answer.
 * binkd does this in PWD(): ND without NDA is symmetric, and a
 * configured ND is dropped when the caller supports neither.
 * Outbound keeps the bits until M_OK, which drops a one-sided ND
 * that came without NDA.
 */
static void binkp_nd_answer(BPS *bp)
{
	if (( bp->opt_nd & O_WE ) && !( bp->opt_nd & O_EXT ))
		bp->opt_nd |= O_THEY;
	if ( !( bp->opt_nd & O_WE ) && !( bp->opt_nd & O_EXT ))
		bp->opt_nd &= ~O_THEY;
}


/*
 * FSP-1027 keeps the M_GOT line on disk before the outbound file
 * is removed. The next session offers that line first, with no
 * payload, so a peer that still has the temp can rename it.
 * Failure leaves the outbound file in place.
 */
static int nd_status_write(BPS *bp, const char *name, long size, time_t mtime)
{
	ftnaddr_t *fa;

	if ( !rnode || !rnode->addrs || !name || !*name )
		return 0;
	fa = &rnode->addrs->addr;
	if ( !outbound_put_bpstatus( fa, name, (size_t) size, mtime ))
		return 0;
	xfree( bp->ostatus.bp.name );
	bp->ostatus.bp.name = xstrdup( name );
	bp->ostatus.bp.size = (size_t) size;
	bp->ostatus.bp.time = mtime;
	bp->ostatus.bp.flags = 1;
	return 1;
}

static void nd_status_clear(BPS *bp)
{
	if ( !rnode || !rnode->addrs )
		return;
	if ( !bp->ostatus.bp.name )
		return;
	if ( !outbound_put_bpstatus( &rnode->addrs->addr, NULL, 0, 0 ))
		return;
	xfree( bp->ostatus.bp.name );
	memset( &bp->ostatus.bp, 0, sizeof( bp->ostatus.bp ));
}


/*
 * Completes binkp handshake
 */
static int binkp_hsdone(BPS *bp)
{
	char *p, *why, tmp[256];

	if ( bp->opt_nd == O_WE || bp->opt_nd == O_THEY )
		bp->opt_nd = O_NO;

	if ( !rnode->phone || !*rnode->phone )
		restrcpy( &rnode->phone, "-Unpublished-" );
	if ( !( rnode->options & O_PWD ) || bp->opt_md != O_YES )
		bp->opt_cr = O_NO;

	/*
	 * Inbound already set O_LST in M_pwd, before abortsession, so
	 * `if listed' is visible while the M_ERR is still plaintext.
	 * Outbound reaches here from M_OK and has not set it yet.
	 * Setting the bit again is harmless. binkplisted no leaves it
	 * clear, which is the old "BinkP is never listed" behaviour.
	 * A missing index is "not in the nodelist" and is not compiled.
	 * listedfrom in_configs does not open the index.
	 */
	binkp_mark_listed();

	/*
	 * Inbound M_ERR is sent from M_pwd before this runs, in
	 * plaintext. Outbound already received M_OK; crypt is set up
	 * first and the error is encrypted when the session asked for
	 * it, same as binkd after_handshake.
	 */
	why = session_abort_text();

	if (( bp->opt_cr & O_WE ) && ( bp->opt_cr & O_THEY )) {
		unsigned long *keys;

		DEBUG(('B',2,"enable crypting messages"));
		bp->opt_cr = O_YES;
		if ( bp->to ) {
			init_keys( bp->keys_out, rnode->pwd );
			init_keys( bp->keys_in, "-" );
			keys = bp->keys_in;
		} else {
			init_keys( bp->keys_in, rnode->pwd );
			init_keys( bp->keys_out, "-" );
			keys = bp->keys_out;
		}
		for( p = rnode->pwd; *p; p++ )
			update_keys( keys, (int) *p );
	}

	if ( why ) {
		binkp_abort( bp, why );
		return 0;
	}

	log_rinfo( rnode );
	write_log( "we have: %d%c mail, %d%c files",
		SIZES( totalm ), SIZEC( totalm ), SIZES( totalf ), SIZEC( totalf ));
	rnode->starttime = time( NULL );
	if ( cfgi( CFG_MAXSESSION ))
		alarm( cci * 60 );
	DEBUG(('S',1,"Maxsession: %d",cci));

	if ( bp->opt_cht & O_WANT )
		chatinit( 0 );
    
	if ( bp->opt_nd & O_WE || ( bp->to && ( bp->opt_nr & O_WANT) && BP_VER( bp ) >= 101 ))
		bp->opt_nr |= O_WE;

	if (( bp->opt_cht & O_WE ) && ( bp->opt_cht & O_WANT ))
		bp->opt_cht = O_YES;

	if ( BP_VER( bp ) > 100 || ( bp->opt_mb & O_WE ))
		bp->opt_mb = O_YES;
	else
		bp->opt_mb = O_NO;

	if ( BP_VER( bp ) > 100 )
		bp->delay_eob = 0;

	snprintf( tmp, 255, "Binkp%s%s%s%s%s%s%s%s%s",
		( rnode->options & O_LST ) ? "/LST" : "",
		( rnode->options & O_PWD ) ? "/PWD" : "",
		( bp->opt_nr & O_WE ) ? "/NR" : "",
		(( bp->opt_nd & O_WE ) && ( bp->opt_nd & O_THEY )) ? "/ND" : "",
		(( !( bp->opt_nd & O_WE )) != ( !( bp->opt_nd & O_THEY ))) ? "/NDA" : "",
		( bp->opt_mb == O_YES ) ? "/MB" : "",
		( bp->opt_md == O_YES ) ? "/MD5" : "/Plain",
		( bp->opt_cr == O_YES ) ? "/CRYPT" : "",
		( bp->opt_cht == O_YES ) ? "/Chat" :"" );
	write_log( "options: %s", tmp );
	IFPerl(if(perl_on_session(tmp)!=S_OK) return 0);
    
	title( "%sbound session %s", bp->to ? "Out" : "In",
		ftnaddrtoa( session_id_addr( bp->remaddr )));
	qemsisend( rnode );
	qpreset( 0 );
	qpreset( 1 );

	sendf.allf = totaln;
	sendf.ttot = totalf + totalm;
	recvf.ttot = rnode->netmail + rnode->files;
	effbaud = rnode->speed;
	bp->oflist = fl;
	outbound_getstatus( &rnode->addrs->addr, &bp->ostatus );

	sline( "Binkp session" );
    
	bp->mib = 0;
	bp->init = 0;

	DEBUG(('B',1,"established binkp/%d.%d session. (nr,nd,md,mb,cr,cht)=(%d,%d,%d,%d,%d,%d)",
		bp->ver_major,
		bp->ver_minor,
		bp->opt_nr,
		bp->opt_nd,
		bp->opt_md,
		bp->opt_mb,
		bp->opt_cr,
		bp->opt_cht));

	return 1;
}


/*
 * Name stored under inbound for one M_FILE token.
 *
 * The token is what we echo in M_GOT / M_SKIP / M_GET, unchanged, so
 * the sender can match the offer. This function only decides the
 * single component rxopen() is given. FTS-1026 allows '/' and ':' in
 * a file name; writing that string beside the inbound directory would
 * leave the directory. "\" is the other separator on Windows.
 *
 * \xHH is decoded when both digits are hexadecimal. A short escape
 * stays as text and is cleaned with the rest. An encoded NUL would
 * hide the tail of the name, so the offer is refused. Only the last
 * component of either slash is kept. Empty, "." and ".." are refused.
 * A component that does not fit in the buffer we can pass to rxopen()
 * is refused rather than cut. Controls, slash, backslash and colon
 * inside the component become '_'.
 *
 * Returns 1 and a NUL-terminated name in dst. Returns 0 when the
 * offer must not be opened.
 */
static int binkp_disk_name(const char *wire, char *dst, size_t dstsz)
{
	char		comp[MAX_PATH];
	size_t		n = 0;
	int		overflow = 0;
	const unsigned char *s;

	if ( !wire || !dst || dstsz < 2 )
		return 0;

	s = (const unsigned char *) wire;
	while ( *s ) {
		unsigned char c;

		if ( s[0] == '\\' && ( s[1] == 'x' || s[1] == 'X' )
			&& isxdigit( s[2] ) && isxdigit( s[3] )) {
			c = (unsigned char) hexdcd( (char) s[2], (char) s[3] );
			s += 4;
		} else
			c = *s++;

		/* A decoded NUL ends C strings. The bytes after it would be dropped. */
		if ( c == '\0' )
			return 0;
		if ( c == '/' || c == '\\' ) {
			n = 0;
			overflow = 0;
			continue;
		}
		if ( overflow )
			continue;
		if ( n + 1 >= sizeof( comp ) || n + 1 >= dstsz ) {
			overflow = 1;
			continue;
		}
		comp[n++] = (char) c;
	}

	if ( overflow || n == 0 )
		return 0;
	comp[n] = '\0';
	if ( strcmp( comp, "." ) == 0 || strcmp( comp, ".." ) == 0 )
		return 0;

	{
		size_t i;

		for ( i = 0; i < n; i++ ) {
			unsigned char c = (unsigned char) comp[i];

			if ( c < 32 || c == 127 || c == '/' || c == '\\' || c == ':' )
				comp[i] = '_';
		}
	}

	memcpy( dst, comp, n + 1 );
	return 1;
}


/*
 * A sender that cannot delete a file offers it again after every M_GOT.
 * The third offer in a row of the same name and size drops the session.
 * A normal transfer is one offer. NR mode sends M_FILE twice, so one
 * further repeat ends it. A different name or size starts the count over.
 * The name compared is the M_FILE token, the same string kept in rfname.
 */
#define BINKP_REPEAT_MAX 3

/*
 * Bytes already in inbound/tmp for this offer: a shorter regular file
 * with the same mtime, or 0 when reception starts at the beginning.
 * Does not open the file. M_GET is answered with this length.
 */
static long binkp_resume_have(const char *disk, long fsize, time_t local)
{
	char		p[MAX_PATH + 5];
	struct stat	sb;

	if ( fsize <= 0 || !disk || !*disk || !cfgs( CFG_INBOUND ))
		return 0;
	if ( !pathfit( p, sizeof( p ), cfgs( CFG_INBOUND ), "/tmp/", disk ))
		return 0;
	if ( stat( p, &sb ) || !S_ISREG( sb.st_mode ))
		return 0;
	if ( sb.st_size <= 0 || sb.st_size >= fsize || sb.st_mtime != local )
		return 0;
	return (long) sb.st_size;
}

static int binkp_repeat_limit(BPS *bp, const char *fname, long fsize)
{
	if ( bp->rfname && bp->rpt_size == fsize && fname
		&& !strncasecmp( fname, bp->rfname, MAX_PATH ))
		bp->rpt_cnt++;
	else {
		bp->rpt_cnt = 1;
		bp->rpt_size = fsize;
	}

	if ( bp->rpt_cnt < BINKP_REPEAT_MAX )
		return 1;

	write_log( "Binkp: %s (%ld bytes) offered %d times in a row, session dropped",
		fname, fsize, bp->rpt_cnt );
	binlog_set_result( "repeated file" );
	msgs( BPM_ERR, "File offered too many times" );
	bp->rc = S_FAILURE;
	return 0;
}


/*
 * Bytes reached this side but did not land in inbound. FTS-1026
 * treats a failed write as session failure, and a session may be
 * aborted only with M_ERR or M_BSY. M_GOT would let the sender
 * delete its copy. M_SKIP is the "could not create the file" row
 * and keeps the batch going; that path stays in M_file().
 * binkd sends this same text from inb_done() and drops.
 *
 * The caller closes the temp first. Closing it here would be
 * wrong after rxunpark(): that call installs the held file's
 * name into recvf, so a second close could stamp a different
 * open file with the held name. An in-progress send is closed
 * as an error so its descriptor does not leak. flexecute runs
 * only on M_GOT and M_SKIP, so the outbound file stays queued.
 * Returns 0 so the protocol loop stops. bps->error stays clear,
 * and the M_ERR queued here is flushed before the socket closes.
 */
static int binkp_save_error(BPS *bp)
{
	write_log( "Binkp: can't save received file, session aborted" );
	binlog_set_result( "save error" );
	msgs( BPM_ERR, "Local error saving file" );
	bp->rc = bp->to ? ( S_REDIAL | S_ADDTRY ) : S_BUSY;
	if ( txfd )
		txclose( &txfd, FOP_ERROR );
	bp->send_file = 0;
	bp->recv_file = 0;
	bp->wait_got = 0;
	bp->wait_for_get = 0;
	return 0;
}


/*
 * The peer moved on while a file was still open: the next M_FILE, or
 * M_EOB. A count that already matches the offer is a finished file
 * (including an empty one, which never produces a data frame) and is
 * published. The peer is told with M_GOT, the same way the last data
 * block does it: otherwise the sender keeps the file and offers it
 * again. Anything short stays in inbound/tmp and is not acknowledged.
 * Publishing it would hand the tosser a truncated packet.
 *
 * M_EOB does not close a short file. binkd before 2008, asked with M_GET
 * for a file it has sent in full, answers M_FILE, M_EOB and only then
 * the data. The file stays open and the session waits for the rest; a
 * peer that sends nothing more runs into the usual timeout.
 *
 * ND parks a file when its last byte arrives. The next M_FILE or
 * M_EOB is the proof that M_GOT got there, so a file still open
 * at that point (an empty one has no data frame) is published
 * here too. rxunpark() publishes the one that was parked earlier.
 * Returns 0 when a held file could not be published.
 */
static int binkp_recv_abandon(BPS *bp, int eob)
{
	char	tmp[512];

	/* Both the next file and M_EOB confirm a finished receive. */
	if ( rxunpark() != FOP_OK ) {
		write_log( "Binkp: can't publish held file" );
		return binkp_save_error( bp );
	}

	if ( !bp->recv_file )
		return 1;

	/*
	 * Quote the token the peer sent. A disk name can differ, and the
	 * sender matches this string against its offer.
	 */
	snprintf( tmp, sizeof( tmp ), "%s %lu %s",
		bp->rfname ? bp->rfname : ( recvf.fname ? recvf.fname : "file" ),
		(unsigned long) ( recvf.ftot < 0 ? 0 : recvf.ftot ),
		bp->rftime ? bp->rftime : "0" );

	if ( recvf.ftot >= 0 && bp->rxpos == (size_t) recvf.ftot ) {
		/*
		 * This M_FILE or M_EOB is the confirmation FSP-1027
		 * waits for, so a file still open here is published.
		 * Holding it would fill the one park slot and the
		 * file that follows could not be saved. The usual
		 * path parked the file in store_data(); rxunpark()
		 * above is what publishes that one.
		 */
		{
			int	closed = rxclose( &rxfd, FOP_OK );

			if ( closed == FOP_ERROR ) {
				/*
				 * Rename into inbound failed. The temp is
				 * already closed and stamped. M_ERR, not
				 * M_SKIP: the batch stops, the same way
				 * binkd leaves inb_done().
				 */
				sline( "Binkp: file close error" );
				bp->recv_file = 0;
				return binkp_save_error( bp );
			}
			if ( closed != FOP_OK )
				msgs( BPM_SKIP, "%s", tmp );
			else
				msgs( BPM_GOT, "%s", tmp );
		}
	} else if ( eob ) {
		DEBUG(('B',1,"M_EOB before the end of \"%s\" (%lu of %lu), waiting for data",
			recvf.fname ? recvf.fname : "file",
			(unsigned long) bp->rxpos,
			(unsigned long) recvf.ftot ));
		return 1;
	} else {
		write_log( "Binkp: \"%s\" closed unfinished (%lu of %lu)",
			recvf.fname ? recvf.fname : "file",
			(unsigned long) bp->rxpos,
			(unsigned long) recvf.ftot );
		rxclose( &rxfd, FOP_SUSPEND );
	}
	bp->recv_file = 0;
	qpfrecv();
	return 1;
}


/*
 * Process M_FILE command
 */
static int M_file(BPS *bp, byte *arg)
{
	char	*buf = (char *) arg, *fname = NULL, *time_tok = NULL, *size_tok = NULL, *wire;
	char	disk[MAX_PATH];
	long	fsize, foffs;
	int	parsed;
	time_t	local;

	DEBUG(('B',3,"FILE %s", buf));

	if ( !bp_xfer_ok( bp, "M_FILE" ))
		return 0;

	if ( bp->sent_eob && bp->recv_eob )
		bp->sent_eob = 0;
	bp->cls = 1;
	bp->recv_eob = 0;

	if ( !binkp_recv_abandon( bp, 0 ))
		return 0;

	parsed = file_parse( buf, &fname, &fsize, NULL, &time_tok, &foffs,
		&size_tok, 1 );
	if ( parsed == 0 ) {
		msgs( BPM_ERR, "M_FILE: unparsable file info: \"%s\"", buf );
		write_log( "Binkp: got unparsable file info: \"%s\"", buf );
		if ( bp->send_file )
			txclose( &txfd, FOP_ERROR );
		bp->rc = ( bp->to ? S_REDIAL | S_ADDTRY : S_BUSY );
		return 0;
	}
	/*
	 * A number that does not fit is this file only. The session
	 * stays up. The skip quotes the tokens the peer sent, so a
	 * sender that parsed them can drop the offer. Data frames that
	 * still arrive have recv_file clear and are ignored.
	 */
	if ( parsed < 0 ) {
		write_log( "Binkp: \"%s\" size or offset is not usable, skipped",
			fname );
		if ( !binkp_repeat_limit( bp, fname, -1 ))
			return 0;
		xfree( bp->rfname );
		bp->rfname = xstrdup( fname );
		msgs( BPM_SKIP, "%s %s %s", bp->rfname,
			size_tok ? size_tok : "0",
			time_tok ? time_tok : "0" );
		return 1;
	}

	if ( !binkp_repeat_limit( bp, fname, fsize ))
		return 0;

	/* wire is answered to the sender. local is stored on the file. */
	wire = binkp_reply_time( time_tok, &local );

	/*
	 * A repeated offer for the file currently being received (the
	 * same name, size, time and offset) is ignored. rxfd must still
	 * be open: after a finished receive it is NULL, and setting
	 * recv_file anyway makes the next data block fwrite a closed
	 * stream. That repeated offer is handled below, usually as a skip.
	 */
	if ( bp->recv_file && rxfd
		&& bp->rfname && bp->rftime && wire
		&& !strncasecmp( fname, bp->rfname, MAX_PATH )
		&& !strcmp( bp->rftime, wire )
		&& recvf.ftot == fsize && recvf.soff == foffs )
	{
		xfree( wire );
		return 1;
	}

	xfree( bp->rfname );
	xfree( bp->rftime );
	bp->rftime = wire;
	bp->rmtime = local;
	/*
	 * rfname is the token the peer sent. Replies quote it so the
	 * sender's comparison succeeds. disk is the only name opened.
	 */
	bp->rfname = xstrdup( fname );

	if ( !binkp_disk_name( fname, disk, sizeof( disk ))) {
		write_log( "Binkp: file name \"%s\" is not a safe name, skipped", fname );
		msgs( BPM_SKIP, "%s %lu %s", bp->rfname, (long) fsize,
			bp->rftime ? bp->rftime : "0" );
		return 1;
	}
	if ( strcmp( fname, disk ) != 0 )
		write_log( "Binkp: file name \"%s\" stored as \"%s\"", fname, disk );

	/*
	 * A previous ND batch finished the bytes and then dropped
	 * before the rename. The sender is offering it again (a real
	 * file, or binkd's status replay). Do not truncate the temp.
	 * Without ND the rename happens now. An offer whose offset
	 * is the file size is FSP-1027's confirmation, so the temp
	 * is renamed now even in ND. Any other reoffer only acks;
	 * M_EOB or the next different file does the rename.
	 */
	if ( rx_tmp_done( disk, (off_t) fsize, local )) {
		int confirm = ( foffs >= 0 && foffs == fsize );

		write_log( "Binkp: \"%s\" already complete", disk );
		if ( rxhold_name( disk, local, (off_t) fsize ) != FOP_OK
			|| ( ( confirm || !( bp->opt_nd & O_THEY )) && rxunpark() != FOP_OK )) {
			write_log( "Binkp: can't publish \"%s\"", disk );
			return binkp_save_error( bp );
		}
		msgs( BPM_GOT, "%s %lu %s", bp->rfname, (long) fsize,
			bp->rftime ? bp->rftime : "0" );
		return 1;
	}

	/*
	 * Offset -1, or an offer that is not at the resume point, is
	 * M_GET. The file is opened only when the offer matches.
	 */
	{
		long have = binkp_resume_have( disk, fsize, local );

		if ( foffs == -1 || foffs != have ) {
			if ( !( bp->opt_nr & O_THEY ))
				bp->opt_nr |= O_THEY;
			DEBUG(('B',2,"GET \"%s\" from %ld (offer %ld)",
				disk, have, foffs ));
			msgs( BPM_GET, "%s %lu %s %ld", bp->rfname, (long) fsize,
				bp->rftime ? bp->rftime : "0", have );
			return 1;
		}
	}

	/*
	 * Offer matches our resume point (including 0). rxopen() does
	 * not log; "start recv" is once the bytes will follow.
	 */
	switch( rxopen( disk, local, fsize, &rxfd )) {
	case FOP_ERROR:
		/*
		 * Could not create the temp. FTS-1026 answers that with
		 * M_SKIP and keeps the session: the file is postponed,
		 * not a write that failed after the bytes arrived.
		 */
		write_log( "Binkp: error open file for write \"%s\"", recvf.fname );

	case FOP_SUSPEND:
		DEBUG(('B',2,"trying to suspend file \"%s\"", recvf.fname ));
		msgs( BPM_SKIP, "%s %lu %s", bp->rfname, (long) recvf.ftot, bp->rftime );
		break;

	case FOP_SKIP:
		DEBUG(('B',2,"trying to skip file \"%s\"", recvf.fname ));
		msgs( BPM_GOT, "%s %lu %s", bp->rfname, (long) recvf.ftot, bp->rftime );
		break;

	case FOP_OK:
	case FOP_CONT:
		/*
		 * The offer is at the resume point. FOP_CONT continues a
		 * short temp; FOP_OK starts at offset 0.
		 */
		if ( !( bp->opt_nr & O_THEY ))
			bp->opt_nr |= O_THEY;
		bp->recv_file = 1;
		bp->rxpos = (size_t) recvf.soff;
		rx_log_start();
		if ( bp->rxpos == (size_t) recvf.ftot ) {
			/*
			 * Nothing is left to receive: an empty file, or
			 * a resume at the end. A sender need not send a
			 * data frame then (qico does not), and it waits
			 * for M_GOT: finish the file now, as the last
			 * data block does.
			 */
			char	tmp[512];

			snprintf( tmp, sizeof( tmp ), "%s %lu %s", bp->rfname,
				(unsigned long) recvf.ftot,
				bp->rftime ? bp->rftime : "0" );
			return binkp_recv_complete( bp, tmp );
		}
		break;
	}

	return 1;
}


/*
 * Process M_PWD command
 */
static int M_pwd(BPS *bp, byte *arg)
{
	char	*buf = skip_blanks((char *) arg );
	char	*exp_pwd = NULL, *got_pwd = NULL, tmp[129];
	int	have_CRAM = !strncasecmp( buf, "CRAM-MD5-", 9 );
	/*
	 * A configured secret, not the session label. "-" and a missing
	 * password are "not required", same as binkd expected_pwd. O_PWD
	 * is set below only when this secret matches.
	 */
	int	need_pwd = bp_pwd_set( rnode->pwd );
	int	bad_pwd;

	DEBUG(('B',3,"PWD"));

	if ( !bp_login_ok( bp, "M_PWD" ))
		return 0;
	if ( !bp->got_adr ) {
		write_log( "Binkp: M_PWD before M_ADR" );
		binlog_set_result( "unexpected command" );
		msgs( BPM_ERR, "Protocol error" );
		bp->rc = S_FAILURE;
		return 0;
	}

	if ( bp->to ) {
		DEBUG(('B',1,"unexpected password from remote on outgoing call"));
		binlog_set_result( "unexpected password" );
		bp->rc = S_FAILURE;
		return 0;
	}

	DEBUG(('B',4,"have_CRAM: %d, need_pwd: %d, MD_chal: %.8p", have_CRAM, need_pwd,
		bp->MD_chal));

	if ( bp->MD_chal ) {
		if ( have_CRAM ) {
			got_pwd = buf + 9;
			exp_pwd = md5_digest( rnode->pwd, bp->MD_chal );
			if ( exp_pwd == NULL ) {
				msgs( BPM_ERR, "Can't build digest" );
				binlog_set_result( "bad password" );
				bp->rc = S_FAILURE;
				return 0;
			}
			bp->opt_md |= O_THEY;
		} else if ( bp->opt_md & O_NEED ) {
			log_rinfo( rnode );
			write_log( "Remote does not support MD5" );
			binlog_set_result( "no MD5" );
			msgs( BPM_ERR, "You must support MD5" );
			bp->rc = S_FAILURE;
			return 0;
		}
	}
    
	if ( !bp->MD_chal || ( !have_CRAM && !( bp->opt_md & O_NEED ))) {
		got_pwd = buf;
		exp_pwd = xstrdup( rnode->pwd );
	}

	/*
	 * Plaintext is case-sensitive (binkd strcmp). CRAM-MD5 hex is
	 * case-insensitive: A-F and a-f are the same digest.
	 */
	if ( !exp_pwd || !got_pwd )
		bad_pwd = 1;
	else if ( have_CRAM )
		bad_pwd = strcasecmp( exp_pwd, got_pwd );
	else
		bad_pwd = strcmp( exp_pwd, got_pwd );

	if ( need_pwd ) {
		if ( bad_pwd ) {
			log_rinfo( rnode );
			write_log( "Bad password" );
			binlog_set_result( "bad password" );
			msgs( BPM_ERR, "Security violation" );
			xfree( exp_pwd );
			rnode->options |= O_BAD;
			bp->rc = S_FAILURE;
			return 0;
		}
		/* Matched. From here O_PWD is the protected-session label. */
		rnode->options |= O_PWD;
	} else if ( bad_pwd ) {
		write_log( "Remote proposed a password" );
	}

	if (( bp->opt_md & ( O_THEY | O_WANT )) == ( O_THEY | O_WANT ))
		bp->opt_md = O_YES;

	if ( !( rnode->options & O_PWD ) || bp->opt_md != O_YES )
		bp->opt_cr = O_NO;

	/*
	 * abortsession runs before hsdone, while M_ERR is still
	 * plaintext. Addresses and the protected bit are already set.
	 * Listed must be set here too: otherwise `if !listed' is true
	 * for every inbound BinkP session and drops a node that the
	 * outbound path, which marks listed in hsdone, would accept.
	 */
	binkp_mark_listed();

	{
		char *why = session_abort_text();

		if ( why ) {
			xfree( exp_pwd );
			binkp_abort( bp, why );
			return 0;
		}
	}

	binkp_nd_answer( bp );

	snprintf( tmp, 128, "%s%s%s%s%s%s",
		( bp->opt_nr & O_WANT ) ? " NR" : "",
		( bp->opt_nd & O_THEY ) ? " ND" : "",
		( bp->opt_mb & O_WANT ) ? " MB" : "",
		( bp->opt_cht & O_WANT ) ? " CHAT" : "",
		(( !( bp->opt_nd & O_WE )) != ( !( bp->opt_nd & O_THEY ))) ? " NDA": "",
		(( bp->opt_cr & O_WE ) && ( bp->opt_cr & O_THEY )) ? " CRYPT" : "" );
	if ( strlen( tmp ))
		msgs( BPM_NUL, "OPT%s", tmp );

	msgs( BPM_NUL, "TRF %lu %lu", totalm, totalf );
	msgs( BPM_OK, "%ssecure", ( rnode->options & O_PWD ) ? "" : "non-" );

	xfree( exp_pwd );
	return binkp_hsdone( bp );
}


/*
 * Process M_OK command
 */
static int M_ok(BPS *bp, byte *arg)
{
	char *buf = (char *) arg;

	DEBUG(('B',3,"OK %s", buf));

	if ( !bp_login_ok( bp, "M_OK" ))
		return 0;
	if ( !bp->got_adr ) {
		write_log( "Binkp: M_OK before M_ADR" );
		binlog_set_result( "unexpected command" );
		msgs( BPM_ERR, "Protocol error" );
		bp->rc = S_FAILURE;
		return 0;
	}

	if ( !bp->to ) {
		DEBUG(('B',1,"unexpected M_OK (%s) from remote on incoming call", buf));
		binlog_set_result( "unexpected command" );
		bp->rc = S_FAILURE;
		return 0;
	}

	buf = skip_blanks( buf );

	if (( rnode->options & O_PWD ) && buf ) {
		char *t;

		while(( t = strsep( &buf, " \t" )))
			if ( strcmp( t, "non-secure" ) == 0 ) {
				bp->opt_cr = O_NO;
				rnode->options &= ~(O_PWD);
				break;
			}
	}

	return binkp_hsdone( bp );
}


/*
 * Process M_EOB command
 */
static int M_eob(BPS *bp, byte *arg)
{
	DEBUG(('B',3,"EOB"));

	/*
	if ( chattimer && bp->sent_eob==2 && bp->recv_eob==2 ) {
		bp->opt_cht = O_NO;
	}
	*/

	if ( !binkp_recv_abandon( bp, 1 ))
		return 0;

	bp->recv_eob = 1;
	bp->delay_eob = 0;

	if ( !bp->oflist && bp->nofiles ) {
		for( bp->oflist = fl; bp->oflist && !bp->oflist->sendas; bp->oflist = bp->oflist->next );

		if ( bp->oflist ) {
			bp->oflist = fl;
			bp->nofiles = 0;
		}
	}

	DEBUG(('B',4,"cls=%d, sent_eob=%d, recv_eob=%d", bp->cls, bp->sent_eob, bp->recv_eob));

	return 1;
}


/*
 * Process M_ERR command
 */
static int M_err(BPS *bp, byte *arg)
{
	char *buf = (char *) arg;

	DEBUG(('B',3,"ERR %s", buf));
	write_log("Binkp error: \"%s\"", buf );
	binlog_set_result( "binkp error" );
    
	ERR_CLOSE( bp );
	bp->rc = ( bp->to ? S_REDIAL | S_ADDTRY : S_BUSY );

	return 0;
}


/*
 * Process M_BSY command
 */
static int M_bsy(BPS *bp, byte *arg)
{
	char *buf = (char *) arg;
    
	DEBUG(('B',3,"BSY %s", buf));
	write_log( "Binkp busy: \"%s\"", buf );
	binlog_set_result( "busy" );

	ERR_CLOSE( bp );
	bp->rc = ( bp->to ? S_REDIAL | S_ADDTRY : S_BUSY );

	return 0;
}


/*
 * Process M_GET command
 */
static int M_get(BPS *bp, byte *arg)
{
	char	*buf = (char *) arg, *fname;
	char	tbuf[32];
	long	fsize, foffs;
	int	parsed;
	time_t	ftime;

	DEBUG(('B',3,"GET %s", buf));

	if ( !bp_xfer_ok( bp, "M_GET" ))
		return 0;

	parsed = file_parse( buf, &fname, &fsize, &ftime, NULL, &foffs, NULL, 0 );
	if ( parsed < 0 ) {
		write_log( "Binkp: M_GET size or offset is not usable, ignored" );
		return 1;
	}
	if ( parsed ) {
		if ( bp->nd_stat && sendf.fname
			&& !strncasecmp( fname, sendf.fname, MAX_PATH )
			&& sendf.mtime == ftime && sendf.ftot == fsize )
		{
			/*
			 * Status replay has no local file. Offset 0 means
			 * the peer already stored it and must not be sent
			 * the bytes again. Offset at the end means the
			 * temp is complete: one empty data frame lets the
			 * peer finish and answer M_GOT.
			 */
			if ( foffs < 0 )
				foffs = 0;
			bp->wait_for_get = 0;
			bp->txpos = (size_t) foffs;
			binkp_put_time( tbuf, sizeof( tbuf ), sendf.mtime );
			msgs( BPM_FILE, "%s %lu %s %ld", sendf.fname, (long) sendf.ftot,
				tbuf, foffs );
			if ( foffs == 0 || foffs == sendf.ftot )
				bp->send_eof = 1;
			return 1;
		}
		/*
		 * The file may be sent to the end already and wait for
		 * M_GOT: without NR the whole of a small file is in the
		 * socket before the M_GET of a receiver that has a part of
		 * it comes back. The receiver drops the data that came after
		 * its M_GET, so send the file again from the offset it asks.
		 */
		if (( bp->send_file || ( bp->wait_got && txfd )) && sendf.fname
			&& !strncasecmp( fname,sendf. fname, MAX_PATH)
			&& sendf.mtime == ftime && sendf.ftot == fsize )
		{
			if ( foffs < 0 || foffs > sendf.ftot
				|| fseeko( txfd, foffs, SEEK_SET ) < 0 )
			{
				write_log( "can't send file from requested offset" );
				msgs( BPM_ERR, "Can't send file from requested offset" );
				txclose( &txfd, FOP_ERROR );
				bp->send_file = bp->wait_got = 0;
			} else {
				if ( bp->wait_got ) {
					DEBUG(('B',1,"M_GET for %s after its end: send it again from %ld",
						sendf.fname, foffs));
					bp->wait_got = 0;
					bp->send_file = 1;
				}
				sendf.soff = sendf.foff = bp->txpos = foffs;
				bp->wait_for_get = 0;
				binkp_put_time( tbuf, sizeof( tbuf ), sendf.mtime );
				msgs( BPM_FILE, "%s %lu %s %ld", sendf.fname, (long) sendf.ftot,
					tbuf, foffs );
				if ( foffs == sendf.ftot )
					bp->send_eof = 1;
			}
		} else
			write_log( "Binkp: got M_GET for unknown file" );
	} else
		DEBUG(('B',1,"got unparsable fileinfo"));

	return 1;
}


/*
 * Process M_GOT/M_SKIP commands
 */
static int M_gotskip(BPS *bp, byte *arg)
{
	char 	*buf = (char *) arg;
	char 	*fname;
	int 	id = *bp->rx_buf;
	int	parsed;
	long 	fsize;
	time_t	ftime;

	DEBUG(('B',3,"%s %s", mess[id], buf));

	if ( !bp_xfer_ok( bp, mess[id] ))
		return 0;

	parsed = file_parse( buf, &fname, &fsize, &ftime, NULL, NULL, NULL, 0 );
	if ( parsed < 0 ) {
		write_log( "Binkp: M_%s size is not usable, ignored", mess[id] );
		return 1;
	}
	if ( parsed ) {
        	if ( sendf.fname && !strncasecmp( fname, sendf.fname, MAX_PATH )
			&& sendf.mtime == ftime && sendf.ftot == fsize )
		{
			if ( bp->nd_stat ) {
				/*
				 * The queue file is already gone. M_GOT on
				 * the saved line (including a GOT that
				 * answers M_FILE -1, before any M_GET)
				 * drops the line. M_SKIP keeps it. There
				 * is nothing to flexecute.
				 */
				bp->nd_stat = 0;
				bp->send_file = 0;
				bp->send_eof = 0;
				bp->wait_for_get = 0;
				bp->wait_got = 0;
				if ( id == BPM_GOT )
					nd_status_clear( bp );
				qpfsend();
				return 1;
			}

			if ( bp->send_file ) {
				DEBUG(('B',1,"file %s %s",
					sendf.fname,
					( id == BPM_GOT ) ? "skipped" : "suspended"));

				txclose( &txfd, ( id == BPM_GOT ) ? FOP_SKIP : FOP_SUSPEND );
				bp->ticskip = ( id == BPM_GOT ) ? 1 : 2;
				bp->oflist->suspend = ( id == BPM_SKIP );
				flexecute( bp->oflist );
				bp->send_file = 0;
				qpfsend();
				return 1;
			}
        
			if ( bp->wait_got ) {
				int nd_saved = 0;

				DEBUG(('B',1,"file %s %s",
					sendf.fname,
					( id == BPM_GOT ) ? "done" : "suspended"));
				
				bp->wait_got = 0;
				if ( id == BPM_GOT && ( bp->opt_nd & O_WE )) {
					nd_saved = nd_status_write( bp, sendf.fname,
						(long) sendf.ftot, sendf.mtime );
					/*
					 * The line is for the next session.
					 * Offering it again now makes the peer
					 * ack the same file twice and clears
					 * the line before M_EOB.
					 */
					if ( nd_saved )
						bp->nd_stat_sent = 1;
				}
				txclose( &txfd, ( id == BPM_GOT ) ? FOP_OK : FOP_SUSPEND );
				if ( id == BPM_GOT && ( bp->opt_nd & O_WE ) && !nd_saved && bp->oflist ) {
					bp->oflist->held = 1;
					bp->ticskip = 0;
					write_log( "ND status not saved, %s kept", sendf.fname );
				} else {
					bp->ticskip = ( id == BPM_GOT ) ? 0 : 2;
					bp->oflist->suspend = ( id == BPM_SKIP );
					flexecute( bp->oflist );
				}
				qpfsend();
			} else
				write_log( "Binkp: got M_%s for unknown file", mess[id] );
		}
#if 0        
        if ( bp->send_file && sendf.fname && !strncasecmp( fname, sendf.fname, MAX_PATH )
            && sendf.mtime == ftime && sendf.ftot == fsize ) {

            DEBUG(('B',1,"file %s %s", sendf.fname, ( id == BPM_GOT ) ? "skipped" : "suspended"));
            txclose( &txfd, ( id == BPM_GOT ) ? FOP_SKIP : FOP_SUSPEND );
            if ( id == BPM_GOT ) {
                flexecute( bp->oflist );
                bp->ticskip = 1;
            } else
                bp->ticskip = 2;
            bp->send_file = 0;
            qpfsend();
            return 1;
        }

        if ( bp->wait_got && sendf.fname && !strncasecmp( fname, sendf.fname, MAX_PATH )
            && sendf.mtime == ftime && sendf.ftot == fsize ) {

            DEBUG(('B',1,"file %s %s", sendf.fname, ( id == BPM_GOT ) ? "done" : "suspended"));
            bp->wait_got = 0;
            txclose( &txfd, ( id == BPM_GOT ) ? FOP_OK : FOP_SUSPEND );
            
            if ( id == BPM_GOT ) {
                flexecute( bp->oflist );
                bp->ticskip = 0;
            } else
                bp->ticskip = 2;
            qpfsend();
        } else
            write_log( "Binkp: got M_%s for unknown file", mess[id] );
#endif
	} else
		DEBUG(('B',1,"got unparsable fileinfo"));
	return 1;
}


/*
 * Process M_CHAT command
 */
static int M_chat(BPS *bp, byte *arg)
{
	DEBUG(('B',3,"CHAT"));
	if ( bp->opt_cht == O_YES )
		binkp_devrecv( arg );
	else
		DEBUG(('B',1,"got chat msg with disabled chat"));
	return 1;
}

static int M_template(BPS *bp, byte *arg)
{
	/* char *buf = (char *) arg; */
	return 0;
}

typedef int M_cmd(BPS *bp, byte *arg);

static M_cmd *M_cmds[] = {
    M_nul, M_adr, M_pwd, M_file, M_ok, M_eob, M_gotskip,
    M_err, M_bsy, M_get, M_gotskip, M_template, M_chat
};


static int binkp_send(BPS *bp)
{
	byte	i;
	int	rc = 0;

	DEBUG(('B',4,"send-> nmsgs: %d, tx_ptr: %d, tx_left: %d",
		bp->nmsgs, bp->tx_ptr, bp->tx_left));

	if ( bp->tx_left == 0 ) {			/* tx buffer is empty */
		bp->tx_ptr = bp->tx_left = 0;

		if ( bp->nmsgs ) {			/* there are unsent messages */
			for( i = 0; i < bp->nmsgs; i++ ) {
				if ( bp->mqueue[i].msg ) {
					if ( (unsigned int) (bp->mqueue[i].len + bp->tx_left) > MAX_BLKSIZE )
						break;

					memcpy( (void *) (bp->tx_buf + bp->tx_left),
						bp->mqueue[i].msg, bp->mqueue[i].len );
					bp->tx_left += bp->mqueue[i].len;
					xfree( bp->mqueue[i].msg );
					DEBUG(('B',3,"put msg to tx buf, %d", bp->mqueue[i].len));
				}
			}

			if ( i >= bp->nmsgs ) {		/* all messages were put in tx buf */
				xfree( bp->mqueue );
				bp->nmsgs = 0;
			}
		} else if ( bp->send_eof ) {
			/*
			 * One empty data frame. binkd finishes a file only
			 * when a data frame arrives, including a file whose
			 * temp is already the full size (FSP-1027 replay).
			 */
			mkheader( bp->tx_buf, 0 );
			if ( bp->opt_cr == O_YES )
				encrypt_buf( (void *) bp->tx_buf, BLK_HDR_SIZE, bp->keys_out );
			bp->tx_left = BLK_HDR_SIZE;
			bp->send_eof = 0;
			bp->wait_got = 1;
			bp->send_file = 0;
		} else if ( bp->send_file && txfd && !bp->wait_for_get ) {
			int blksz = MIN( BP_BLKSIZE, sendf.ftot - bp->txpos );

			/*
			 * fread() returns a short count, never -1. A short
			 * read is OK only when this chunk finishes the file.
			 * Anything else (I/O error or a truncated outbound
			 * file) must not look like a successful send.
			 */
			rc = (int) fread( bp->tx_buf + BLK_HDR_SIZE, 1, (size_t) blksz, txfd );
			if ( ferror( txfd )
				|| ( rc < blksz
					&& (size_t) bp->txpos + (size_t) rc != (size_t) sendf.ftot ))
			{
				sline("Binkp: file read error at pos %lu", bp->txpos);
				DEBUG(('B',1,"Binkp: file read error at pos %lu", bp->txpos));
				txclose( &txfd, FOP_ERROR );
				bp->send_file = 0;
			} else {
				DEBUG(('B',2,"read %d bytes of %d (data)", rc, blksz));
				if ( rc ) {
					mkheader( bp->tx_buf, rc );
					if ( bp->opt_cr == O_YES )
						encrypt_buf( (void *) bp->tx_buf, (size_t) (rc + BLK_HDR_SIZE), bp->keys_out );
					bp->txpos += rc;
					sendf.foff += rc;
					bp->tx_left = rc + BLK_HDR_SIZE;
					qpfsend();
				}
				
				if ( rc < BP_BLKSIZE && bp->txpos == sendf.ftot ) {
					bp->wait_got = 1;
					bp->send_file = 0;
				}
			}
		}
	} else {

		DEBUG(('B',4,"send: tx_ptr: %d, tx_left: %d", bp->tx_ptr, bp->tx_left));
		rc = send( tty_fd, bp->tx_buf + bp->tx_ptr, bp->tx_left, 0 );

		bp->saved_errno = errno;

		if ( rc < 0 ) {
			if ( EWBOEA() )
				return 1;
			else {
				bp->error = 1;
				return 0;
			}
		}

		DEBUG(('B',3,"sent: rc=%d (%d)",rc,bp->tx_left,CRYPT(bps)));

		bp->tx_ptr += rc;
		bp->tx_left -= rc;
	}

	return 1;
}


/*
 * The last byte of the file is here: sync it, then M_GOT. With ND the
 * file is parked until the peer confirms; without ND it is renamed
 * into inbound now. tmp is the "name size time" text of the replies.
 * Also used at M_FILE when the offer is at the end of the file (an
 * empty file, or a resume of a complete temp): no data frame comes
 * then, and the sender waits for M_GOT.
 */
static int binkp_recv_complete(BPS *bp, const char *tmp)
{
	int	closed;

	if ( fsync( fileno( rxfd )) != 0 ) {
		int	e = errno;

		bp->recv_file = 0;
		sline( "Binkp: file sync error" );
		write_log( "can't sync %s: %s", recvf.fname, strerror( e ));
		rxclose( &rxfd, FOP_ERROR );
		return binkp_save_error( bp );
	}
	bp->recv_file = 0;
	if ( bp->opt_nd & O_THEY ) {
		if ( rxpark( &rxfd ) != FOP_OK ) {
			write_log( "can't hold %s", recvf.fname );
			/*
			 * rxpark() closes the temp when the sync fails. An
			 * earlier refusal leaves it open.
			 */
			if ( rxfd )
				rxclose( &rxfd, FOP_ERROR );
			return binkp_save_error( bp );
		}
		msgs( BPM_GOT, "%s", tmp );
	} else {
		closed = rxclose( &rxfd, FOP_OK );
		if ( closed == FOP_ERROR ) {
			sline( "Binkp: file close error" );
			return binkp_save_error( bp );
		}
		if ( closed != FOP_OK )
			msgs( BPM_SKIP, "%s", tmp );
		else
			msgs( BPM_GOT, "%s", tmp );
	}
	qpfrecv();
	return 1;
}


/*
 * Store received data to file
 */
static int store_data(BPS *bp)
{
	char	tmp[512];
	int	n;

	DEBUG(('B',4,"got: data %d",bp->rx_size));
	DEBUG(('B',4,"data: rxpos %lu, recvf.foff %lu", (long) bp->rxpos, (long) recvf.foff ));

	snprintf( tmp, 511, "%s %lu %s", bp->rfname, (long) recvf.ftot,
		bp->rftime ? bp->rftime : "0" );

	if ( rxstatus ) {
		msgs(( rxstatus == RX_SUSPEND ) ? BPM_SKIP : BPM_GOT, "%s", tmp );
		rxclose( &rxfd, ( rxstatus == RX_SUSPEND ) ? FOP_SUSPEND : FOP_SKIP );
		bp->recv_file = 0;
		return 1;
	}

	/*
	 * fwrite() returns the number of members written, never -1.
	 * A short write or a failed flush used to look like success
	 * and could still produce M_GOT. The completing block is also
	 * fsync'd before M_GOT, so a crash after the acknowledgement
	 * does not lose the file. A failed write, sync or rename is
	 * M_ERR and the session stops. Intermediate blocks are
	 * flushed only. More data than the offer is not a disk error:
	 * that file is skipped and the session continues.
	 */
	n = (int) fwrite( bp->rx_buf, 1, (size_t) bp->rx_size, rxfd );
	if ( n != bp->rx_size || fflush( rxfd ) != 0 ) {
		int	e = errno;

		bp->recv_file = 0;
		sline( "Binkp: file write error" );
		write_log( "can't write to %s: %s", recvf.fname, strerror( e ));
		rxclose( &rxfd, FOP_ERROR );
		return binkp_save_error( bp );
	} else {
		bp->rxpos += n;
		recvf.foff += n;
		DEBUG(('B',5,"data -> rxpos: %lu, recvf.foff: %lu", (long) bp->rxpos, (long) recvf.foff ));

		qpfrecv();
        
		if ( bp->rxpos > (int) recvf.ftot ) {
			bp->recv_file = 0;
			write_log( "Binkp: got too many data (%lu of %lu expected)",
				(long) bp->rxpos, (long) recvf.ftot );
			rxclose( &rxfd, FOP_SUSPEND );
			msgs( BPM_SKIP, "%s", tmp );
		} else if ( bp->rxpos == (int) recvf.ftot) {
			return binkp_recv_complete( bp, tmp );
		}
	}

	return 1;
}


#define HMD(_x_) ( _x_->is_msg ? "msg" : "data" )

static int binkp_recv(BPS *bp)
{
	int	rc = BPM_NONE, readsz;
	int	blksz = bp->rx_size == -1 ? BLK_HDR_SIZE : bp->rx_size;

	DEBUG(('B',4,"recv-> blksz: %d, rx_ptr: %d, rx_size: %d", blksz, bp->rx_ptr, bp->rx_size));

	if ( blksz == 0 )
		readsz = 0;
	else {
		getevt();

		readsz = recv( tty_fd, &bp->rx_buf[bp->rx_ptr], (size_t) (blksz - bp->rx_ptr), 0 );

		bp->saved_errno = errno;

		if ( readsz < 0 ) {
			if ( EWBOEA() )
				return 1;
			else {
				/*
				 * Same as a dropped carrier. The open temp
				 * must be closed and stamped with the
				 * protocol time, or the next session will
				 * not recognise it and will truncate it.
				 */
				ERR_CLOSE( bp );
				bp->error = 1;
				return 0;
			}
		} else if ( readsz == 0 ) {
			write_log( "rcvd: connection closed by remote host" );
			binlog_set_result( "connection closed" );
			ERR_CLOSE( bp );
			bp->error = -2;
			return 0;
		}

		if ( bp->opt_cr == O_YES )
			decrypt_buf( (void *) &bp->rx_buf[bp->rx_ptr], (size_t) readsz, bp->keys_in );
	}

	bp->rx_ptr += readsz;
	DEBUG(('B',3,"rcvd: %d bytes", readsz ));

	if ( bp->rx_ptr == blksz ) {			/* Received complete block */
		if ( bp->rx_size == -1 ) {		/* Header */
			bp->is_msg = ((byte) *bp->rx_buf) >> 7;
			bp->rx_size = ((bp->rx_buf[0] & 0x7f) << 8 ) + bp->rx_buf[1];
			bp->rx_ptr = 0;
			DEBUG(('B',2,"rcvd header: %d (%s)", bp->rx_size, HMD(bp)));

			if ( bp->rx_size == 0 )
				goto ZeroLen;

			rc = 1;
		} else {				/* Next block */
ZeroLen:
			DEBUG(('B',2,"rcvd block: %d/%d (%s)", bp->rx_size, blksz, HMD(bp)));

			if ( bp->is_msg ) {
				bp->mib++;
                
				if ( bp->rx_size == 0 ) {	/* Handle zero length block */
					DEBUG(('B',1,"Zero length msg - dropped"));
					bp->rx_size = -1;
					bp->rx_ptr = 0;
					return 1;
				}

				rc = *bp->rx_buf;
				bp->rx_buf[bp->rx_ptr] = 0;

				if ( rc > BPM_MAX ) {
					DEBUG(('B',1,"Unknown msg: %d%s, skipped",rc,CRYPT(bps)));
					rc = 1;
				} else {
					DEBUG(('B',2,"rcvd %s '%s'%s",mess[rc],bp->rx_buf + 1,CRYPT(bps)));
					rc = M_cmds[rc]( bps, bp->rx_buf + 1 );
				}
			} else {
				DEBUG(('B',2,"rcvd data, len=%d%s", bp->rx_size, CRYPT(bps)));
				if ( bp->recv_file) {
					rc = store_data( bps );
				} else {
					DEBUG(('B',1,"Ignore received data block"));
					rc = 1;
				}
			}

			bp->rx_ptr = 0;
			bp->rx_size = -1;
		}
	} else
		rc = 1;
    
	return rc;
}
#undef HMD


static void binkp_hs(BPS *bp)
{
	char		tmp[512];
	time_t		tt;
	struct tm	*tm;
	int		offset, negative;
	falist_t	*pp = NULL;
	ftnaddr_t	*ba = NULL;

	DEBUG(('B',1,"Binkp handshake"));

	if ( !bp->to && bp->opt_md ) {
		bp->MD_chal = md5_challenge( NULL );
	}

	if ( !bp->to && bp->MD_chal && ( bp->opt_md & O_WANT )) {
		char chall[129];
		bin2strhex((unsigned char *) chall, bp->MD_chal + 1, bp->MD_chal[0] );
		msgs( BPM_NUL, "OPT CRAM-MD5-%s", chall );
	}

	recode_cfg_copy( tmp, sizeof( tmp ), CFG_STATION );
	msgs( BPM_NUL, "SYS %s", tmp );

	recode_cfg_copy( tmp, sizeof( tmp ), CFG_SYSOP );
	msgs( BPM_NUL, "ZYZ %s", tmp );

	recode_cfg_copy( tmp, sizeof( tmp ), CFG_PLACE );
	msgs( BPM_NUL, "LOC %s", tmp );

	{
		int spd = cfgi( CFG_SPEED );

		recode_cfg_copy( tmp, sizeof( tmp ), CFG_FLAGS );
		msgs( BPM_NUL, "NDL %d,%s", spd, tmp );
	}

	recode_cfg_copy( tmp, sizeof( tmp ), CFG_PHONE );
	if ( tmp[0] )
		msgs( BPM_NUL, "PHN %s", tmp );

	tt = time( NULL );
	tm = localtime( &tt );
	offset = gmtoff( tt );
	if ( offset < 0 ) {
		negative = 1;
		offset = -offset;
	} else
		negative = 0;

	msgs( BPM_NUL, "TIME %s, %2d %s %04d %02d:%02d:%02d %c%02d%02d",
		weekday_names[tm->tm_wday],
		tm->tm_mday,
		month_names[tm->tm_mon],
		tm->tm_year + 1900,
		tm->tm_hour, tm->tm_min, tm->tm_sec,
		negative ? '-' : '+', offset / 3600, offset % 3600 );

	snprintf( tmp, 511 , "%s-%s/%s", progname, version_id, osname );
	strtr( tmp, ' ', '-' );
	msgs( BPM_NUL, "VER %s %s", tmp, BP_PROT "/" BP_VERSION );

	if ( bp->to ) {
		msgs( BPM_NUL, "OPT NDA%s%s%s%s%s",
			( bp->opt_nr  & O_WANT ) ? " NR"    : "",
			( bp->opt_nd  & O_THEY ) ? " ND"    : "",
			( bp->opt_mb  & O_WANT ) ? " MB"    : "",
			( bp->opt_cr  & O_WE   ) ? " CRYPT" : "",
			( bp->opt_cht & O_WANT ) ? " CHAT"  : "" );
	}

	pp = cfgal( CFG_ADDRESS );
	if ( bp->to ) {
		ba = akamatch( bp->remaddr, pp );
		xstrcpy( tmp, ftnaddrtoda( ba ), 511 );
	} else {
		xstrcpy( tmp, ftnaddrtoda( &pp->addr ), 511 );
		pp = pp->next;
		ba = NULL;
	}

	for( ; pp; pp = pp->next )
		if ( &pp->addr != ba ) {
			xstrcat( tmp, " ", 511 );
			xstrcat( tmp, ftnaddrtoda( &pp->addr ), 511 );
		}

	msgs( BPM_ADR, "%s", tmp );
}


int binkpsession(int mode, ftnaddr_t *remaddr)
{
	int		rc = 1, n = 0;
	boolean		rd, wd;
	struct timeval	tv;

	if ( binkp_init( mode ) != OK ) {
		binkp_deinit();
		binlog_set_result( "binkp init failed" );
		if ( mode )
			return (S_REDIAL | S_ADDTRY);
		else
			return S_FAILURE;
	}

	bps->remaddr = remaddr;
	xfree( rnode->phone );

	rxstatus = 0;
	totaln = totalf = totalm = 0;
	got_req = 0;
	receive_callback = receivecb;

	write_log( "starting %sbound Binkp session", mode ? "out" : "in" );
	sline( "Binkp handshake" );

	binkp_hs( bps );

	while ( 1 ) {

		/* select() below can block; refresh before the wait. */
		outbound_touch_busy();

		DEBUG(('B',3,"init: %d, send_file: %d, sent_eob: %d, txfd: %.8p, nofiles: %d",
			bps->init, bps->send_file, bps->sent_eob, txfd, bps->nofiles));

		/*
		 * FSP-1027: a saved M_GOT line is offered before any new
		 * file, even when this session did not negotiate ND.
		 * The peer still holding the temp can rename it.
		 */
		if ( !bps->init && !bps->nd_stat_sent && bps->ostatus.bp.name
			&& !bps->send_file && !bps->wait_got && !bps->wait_for_get && !txfd )
		{
			char tbuf[32];

			bps->nd_stat_sent = 1;
			bps->nd_stat = 1;
			bps->send_file = 1;
			xfree( sendf.fname );
			sendf.fname = xstrdup( bps->ostatus.bp.name );
			sendf.ftot = (int) bps->ostatus.bp.size;
			sendf.mtime = bps->ostatus.bp.time;
			sendf.foff = sendf.soff = 0;
			binkp_put_time( tbuf, sizeof( tbuf ), sendf.mtime );
			if ( bps->opt_nr & O_WE ) {
				bps->txpos = (size_t) -1;
				bps->wait_for_get = 1;
				msgs( BPM_FILE, "%s %lu %s %ld", sendf.fname,
					(long) sendf.ftot, tbuf, (long) -1 );
			} else {
				bps->wait_for_get = 0;
				bps->txpos = (size_t) sendf.ftot;
				msgs( BPM_FILE, "%s %lu %s %ld", sendf.fname,
					(long) sendf.ftot, tbuf, (long) sendf.ftot );
				bps->send_eof = 1;
			}
		}

		if ( !bps->init && !bps->send_file && !bps->wait_got && !bps->nd_stat
			&& !bps->sent_eob && !txfd && !bps->nofiles ) {
			DEBUG(('B',2,"finding files"));
			DEBUG(('B',3,"oflist: %.8p, fl: %.8p", bps->oflist, fl));

			if ( bps->oflist && bps->oflist != fl )
				bps->oflist = bps->oflist->next;

			if ( bps->oflist )
				rc = cfgi( CFG_AUTOTICSKIP ) ? bps->ticskip : 0;

			while( bps->oflist && !txfd ) {
				if ( bps->oflist->held ) {
					bps->oflist = bps->oflist->next;
					continue;
				}
				if ( !bps->oflist->sendas 
					|| ( rc && istic( bps->oflist->tosend ))
					|| !( txfd = txopen( bps->oflist->tosend, bps->oflist->sendas )))
				{
					if ( rc && istic( bps->oflist->tosend )) {
						write_log( "tic file '%s' auto-%sed", bps->oflist->tosend,
							rc == 1 ? "skipp" : "suspend" );
						bps->oflist->suspend = ( rc == 2 );
					}
					flexecute( bps->oflist );
					bps->oflist = bps->oflist->next;
					rc = 0;
				}
			}

			bps->ticskip = 0;
            
			if ( bps->oflist && txfd ) {
				DEBUG(('B',1,"found: %s",sendf.fname));

				bps->send_file = 1;
				bps->txpos = ( bps->wait_for_get = ( bps->opt_nr & O_WE )) ? -1 : 0;
				binkp_clip_send_time();
				{
					char tbuf[32];

					binkp_put_time( tbuf, sizeof( tbuf ), sendf.mtime );
					msgs( BPM_FILE, "%s %lu %s %ld", sendf.fname, (long) sendf.ftot,
						tbuf, (long) bps->txpos );
				}
                
				if ( bps->wait_for_get )
					DEBUG(('B',2,"waiting for M_GET"));
				bps->sent_eob = 0;
				bps->cls = 1;
			} else
				bps->nofiles = 1;
		}
        
		if ( !bps->init && bps->nofiles && !bps->wait_got && !bps->sent_eob && !bps->delay_eob ) {
			msgs( BPM_EOB, NULL );
			bps->sent_eob = 1;
		}

		bps->rc = S_OK;

		/* A file still open after M_EOB: its data is on the way. */
		if ( bps->sent_eob && bps->recv_eob && !bps->recv_file ) {
			DEBUG(('B',4,"mib=%d", bps->mib));
			/* Binkp/1.0, or an empty batch (fewer than 3 msgs): the
			 * session is finished. A non-empty binkp/1.1 batch with
			 * MB means we must start another batch — possibly empty,
			 * which is how both sides agree there is nothing more.
			 *
			 * After resetting the EOB flags we must NOT fall into
			 * select(). The send-EOB test already ran this iteration
			 * while sent_eob was still 1, so we would sit idle for
			 * BP_TIMEOUT (300s) waiting for the remote, who is doing
			 * the same thing (qico-vs-qico hang after GOT). Continue
			 * so the next iteration sends M_EOB if oflist is empty.
			 */
			if ( bps->mib < 3 || BP_VER( bps ) <= 100 )
				break;
			bps->mib = bps->sent_eob = bps->recv_eob = 0;
			continue;
		}

		wd = ( bps->nmsgs || bps->tx_left || bps->send_eof
			|| ( bps->send_file && txfd && !bps->wait_for_get));
		rd = TRUE;
		tv.tv_sec = cfgi( CFG_BPTIMEOUT ) > 0 ? cfgi( CFG_BPTIMEOUT ) : BP_TIMEOUT;
		tv.tv_usec = 0;
		DEBUG(('B',4,"select: r=%d, w=%d, sec=%d, usec=%d", rd, wd, tv.tv_sec, tv.tv_usec));
		rc = tty_select( &rd, &wd, &tv );
		bps->saved_errno = errno;
		DEBUG(('B',4,"select done: %d (r=%d, w=%d)",rc, rd, wd));

		bps->rc = ( bps->to ? S_REDIAL | S_ADDTRY : S_BUSY );
		if ( tty_gothup ) {
			ERR_CLOSE( bps );
			bps->error = -2;
			break;
		} else if ( rc <= 0 ) {
			ERR_CLOSE( bps );
			bps->error = ( rc == 0 ) ? -1 : 1;
			break;
		}

		if ( rd && !binkp_recv( bps ))
			break;

		if ( wd && !binkp_send( bps ))
			break;

		check_cps();
	}
    
	if ( chattimer && bps->sent_eob && bps->recv_eob ) {
		DEBUG(('S',3,"Binkp chat autoclosed (%s)", timer_expired(chattimer) ? "timeout" : "hangup" ));
		msgs( BPM_EOB, NULL );
	}

	rc = bps->rc;
	/*
	 * Both EOBs mean the peer renamed the last file. Drop the
	 * saved line. A drop leaves bps->rc at S_OK from the top of
	 * the loop, so the error flag keeps the line for the retry.
	 */
	if ( rc == S_OK && !bps->error )
		nd_status_clear( bps );
	if ( bps->error == -1 ) {
		write_log( "timeout" );
		binlog_set_result( "timeout" );
	} else if ( bps->error > 0 ) {
		write_log( "%s", strerror( bps->saved_errno ));
		binlog_set_result( "link error" );
	}

	flkill( &fl, rc == S_OK );

	DEBUG(('B',1,"session done, rc=%d", rc));

	while( !bps->error ) {
		if (( n = recv( tty_fd, bps->rx_buf, MAX_BLKSIZE, 0 )) == 0 )
			break;
		if ( n < 0 ) {
			if ( !EWBOEA() )
				bps->error = 1;
			break;
		}
		DEBUG(('B',4,"Purged %d bytes from input stream",n));
	}
        
	while( !bps->error && ( bps->nmsgs || bps->tx_left ) && binkp_send( bps ));
    
	binkp_deinit();

	return rc;
}

#endif
