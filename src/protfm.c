/******************************************************************
 * common protocols' file management
 ******************************************************************/
/*
 * $Id: protfm.c,v 1.18 2005/08/22 17:16:05 mitry Exp $
 *
 * $Log: protfm.c,v $
 * Revision 1.18  2005/08/22 17:16:05  mitry
 * Removed useless static function
 *
 * Revision 1.17  2005/08/16 14:49:01  mitry
 * Replaced strncpy() with xstrcpy()
 *
 * Revision 1.16  2005/08/12 15:36:19  mitry
 * Changed gmtoff()
 *
 * Revision 1.15  2005/05/17 18:17:42  mitry
 * Removed system basename() usage.
 * Added qbasename() implementation.
 *
 * Revision 1.14  2005/05/16 20:32:42  mitry
 * Changed code a bit
 *
 * Revision 1.13  2005/05/06 20:37:38  mitry
 * Fixed dangerous syntax BUG :)
 *
 * Revision 1.12  2005/05/05 19:20:09  mitry
 * Changed rxopen() and rxclose() a bit
 *
 * Revision 1.11  2005/04/08 18:12:31  mitry
 * check_cps() sets tty_gothup to HUP_CPS
 *
 * Revision 1.10  2005/04/07 13:05:11  mitry
 * Added check of nullable tosend arg
 *
 * Revision 1.9  2005/03/31 19:40:38  mitry
 * Update function prototypes and it's duplication
 *
 * Revision 1.8  2005/03/28 17:02:52  mitry
 * Pre non-blocking i/o update. Mostly non working.
 *
 * Revision 1.7  2005/02/23 21:47:47  mitry
 * tty_online and tty_gothup logic
 *
 * Revision 1.6  2005/02/22 13:56:53  mitry
 * Removed warning about difference in signedness
 *
 * Revision 1.5  2005/02/21 16:33:42  mitry
 * Changed tty_hangedup to tty_online
 *
 */

#include "headers.h"

#ifdef HAVE_UTIME_H
#include <utime.h>
#endif

#include <fnmatch.h>
#include "hydra.h"
#include "ls_zmodem.h"
#include "binkp.h"
#include "qipc.h"
#include "tty.h"

/*  Common protocols' vars */
FILE   *txfd=NULL,     *rxfd=NULL;
volatile long    txpos,          rxpos;
word    txblklen,       rxblklen;
byte   *txbuf,         *rxbuf;
/*
word    txretries,      rxretries;
long    txsyncid,       rxsyncid;
dword   txoptions,      rxoptions;
*/
unsigned effbaud=DEFAULT_SPEED;
byte    *rxbufptr;
int     txstate,        rxstate;
byte    *rxbufmax;
long    txstart; /*,        rxstart; */
word    txmaxblklen;
word    timeout;
byte    txlastc;

#define CHAT_BUF 16384
static unsigned char qrcv_buf[MSG_BUFFER]={0};
static unsigned char qsnd_buf[CHAT_BUF]={0};
static unsigned char ubuf[CHAT_BUF];
static char hellostr[MAX_STRING];
static unsigned short qsndbuflen=0;

static char weskipstr[]="recd: %s, 0 bytes, 0 cps [%sskipped]";
static char wesusstr[]="recd: %s, 0 bytes, 0 cps [%ssuspended]";

static int sifname(char *s)
{
	static char ALLOWED_CHARS[] = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ_abcdefghijklmnopqrstuvwxyz";
	static int CHARS = sizeof(ALLOWED_CHARS) / sizeof(char);
	int i;
	for(i = 0; i < CHARS; i++) if(*s < ALLOWED_CHARS[i]) { *s = ALLOWED_CHARS[i]; break; }
	if(i == CHARS) return 1;
	return 0;
}

static char *estimatedtime(off_t size, int cps, unsigned long baud)
{
	static char et[16];
	int h,m,s;
	if (cps < 1) cps = baud / 10;
	if (!cps) cps = 1;
	s = size / cps;
	if (s < 1) s = 1;
	h = s / 3600; s %= 3600;
	m = s / 60;   s %= 60;
	snprintf(et,16,"%02d:%02d:%02d",h,m,s);
	return et;
}

/*
 * CPS of the previous receive, sampled before rxopen() overwrites
 * recvf.start. A transfer shorter than two seconds is ignored, same
 * as the old inline estimate.
 */
static int rx_prevcps;

/*
 * One "start recv" line for a receive that will take data.
 * rxopen() only opens the file. The protocol calls this once it
 * has decided the bytes are coming. soff > 0 is a resumed temp,
 * so the estimate covers the tail. BinkP skips this call when the
 * offer is answered with M_GET: offset -1, or an offset that does
 * not match the bytes already in the temp.
 */
void rx_log_start(void)
{
	off_t left;

	if ( !cfgi( CFG_ESTIMATEDTIME ))
		return;
	if ( recvf.soff > 0 ) {
		left = recvf.ftot - recvf.soff;
		if ( left < 0 )
			left = 0;
		write_log( "start recv: %s, %lu bytes (from %lu), estimated time %s",
			recvf.fname, (long) recvf.ftot, (long) recvf.soff,
			estimatedtime( left, rx_prevcps, effbaud ));
	} else
		write_log( "start recv: %s, %lu bytes, estimated time %s",
			recvf.fname, (long) recvf.ftot,
			estimatedtime( recvf.ftot, rx_prevcps, effbaud ));
}

/*
 * BinkP M_FILE time is Unix UTC (the binkp spec, same as binkd).
 * EMSI, Zmodem, Hydra and Janus carry local time, so those sessions
 * add the zone offset on send and subtract it on receive.
 *
 * A process runs one session. session() sets this before any file is
 * opened, and every transfer goes through rxopen() / txopen().
 */
static int ftime_is_utc;

void prot_ftime_utc(int on)
{
	ftime_is_utc = on ? 1 : 0;
}

int rxopen(char *name, time_t rtime, off_t rsize, FILE **f)
{
	struct stat sb;
	slist_t *i;
	char p[MAX_PATH + 5], bn[MAX_PATH + 5];
	int rc;

	rx_prevcps = ( recvf.start && ( time( NULL ) - recvf.start > 2 ))
		? recvf.cps : (int) ( effbaud / 10 );

	if(!name || !*name) return FOP_ERROR;
	xstrcpy(bn, qbasename(name), MAX_PATH);
	/*
	 * "dir/", "." and ".." name no file in the inbound. binkp drops
	 * them in binkp_disk_name(); Hydra, ZModem and Janus come here
	 * directly. Skip them, or a suspend makes the remote offer them
	 * again in each session.
	 */
	if(!*bn || !strcmp(bn, ".") || !strcmp(bn, "..")) {
		write_log("bad file name '%s' from remote, skipped", name);
		return FOP_SKIP;
	}
	mapname((char*)bn, cfgs(CFG_MAPIN), MAX_PATH);
 	recvf.start=time(NULL);
	xfree(recvf.fname);
 	recvf.fname=xstrdup(bn);
	recvf.mtime = ftime_is_utc ? rtime : rtime - gmtoff( recvf.start );
	recvf.ftot=rsize;
	if(recvf.toff+rsize > recvf.ttot) recvf.ttot+=rsize;
	/*
	 * qcc "file N of M" for the file in progress. The accepted
	 * count is prot_files_rcvd(), after the rename into inbound.
	 */
	recvf.nf++;if(recvf.nf>recvf.allf) recvf.allf++;
	IFPerl(if((rc=perl_on_recv())!=FOP_OK)return rc);
	if(whattype(name)==IS_PKT&&(rsize==60||!rsize)&&cfgi(CFG_KILLBADPKT))return FOP_SKIP;
	rc=skipiftic;skipiftic=0;
	if(rc&&istic(bn)&&cfgi(CFG_AUTOTICSKIP)) {
		write_log(rc==FOP_SKIP?weskipstr:wesusstr,recvf.fname,"auto");
		return rc;
	}
	for(i=cfgsl(CFG_AUTOSKIP);i;i=i->next)
		if(!xfnmatch(i->str, bn, FNM_PATHNAME)) {
			write_log(weskipstr,recvf.fname,"");
			skipiftic=FOP_SKIP;
			return FOP_SKIP;
		}
	for(i=cfgsl(CFG_AUTOSUSPEND);i;i=i->next)
		if(!xfnmatch(i->str, bn, FNM_PATHNAME)) {
			write_log(wesusstr,recvf.fname,"");
			skipiftic=FOP_SUSPEND;
			return FOP_SUSPEND;
		}

	if ( !cfgs( CFG_INBOUND ) || !pathfit( p, sizeof( p ), cfgs( CFG_INBOUND ), "/tmp/", NULL )) {
		write_log( "inbound path too long" );
		write_log( wesusstr, recvf.fname, "" );
		skipiftic = FOP_SUSPEND;
		return FOP_SUSPEND;
	}
	if(stat(p, &sb))
		if(mkdirs(p) && errno!=EEXIST) {
			write_log("can't make directory %s: %s", p, strerror(errno));
			write_log(wesusstr,recvf.fname,"");
			skipiftic=FOP_SUSPEND;
			return FOP_SUSPEND;
		}
	if ( !ccs || !pathfit( p, sizeof( p ), ccs, "/", bn )) {
		write_log( "inbound path too long" );
		write_log( wesusstr, recvf.fname, "" );
		skipiftic = FOP_SUSPEND;
		return FOP_SUSPEND;
	}

	if(!stat(p, &sb) && sb.st_size==rsize) {
		write_log(weskipstr,recvf.fname,"");
		skipiftic=FOP_SKIP;
		return FOP_SKIP;
	}

	if ( !ccs || !pathfit( p, sizeof( p ), ccs, "/tmp/", bn )) {
		write_log( "inbound path too long" );
		write_log( wesusstr, recvf.fname, "" );
		skipiftic = FOP_SUSPEND;
		return FOP_SUSPEND;
	}

	if(!stat(p, &sb)) {
		if(sb.st_size<rsize && sb.st_mtime==recvf.mtime) {
			*f=fopen(p, "ab");
			if(!*f) {
				write_log("can't open file %s for writing: %s", p,strerror(errno));
				write_log(wesusstr,recvf.fname,"");
				skipiftic=FOP_SUSPEND;
				return FOP_SUSPEND;
			}
			recvf.foff = recvf.soff = ftello( *f );
			return FOP_CONT;
		}
	}

	*f=fopen(p, "wb");
	if(!*f) {
		write_log("can't open file %s for writing: %s", p,strerror(errno));
		write_log(wesusstr,recvf.fname,"");
		skipiftic=FOP_SUSPEND;
		return FOP_SUSPEND;
	}
	recvf.foff=recvf.soff=0;
	return FOP_OK;
}

/*
 * Accepted receives and sends. Kept outside pfile_t: nf is the
 * qcc index, and an ND unpark restores only the held file.
 * A skip, a partial and an unpublished hold are not included.
 */
static int	accepted_rcvd;
static int	accepted_sent;

void prot_files_reset(void)
{
	accepted_rcvd = 0;
	accepted_sent = 0;
}

int prot_files_rcvd(void)
{
	return accepted_rcvd;
}

int prot_files_sent(void)
{
	return accepted_sent;
}

int rxclose(FILE **f, int what)
{
	long cps=time(NULL)-recvf.start;
	int rc, overwrite, published = 0, kept_ok = 0;
	char *ss, p[MAX_PATH+5], p2[MAX_PATH+5];
	struct utimbuf ut;struct stat sb;
	slist_t *i;
	off_t got, from;

	if(!f || !*f) return FOP_ERROR;
	/*
	 * toff sums absolute positions, stot sums resume prefixes.
	 * toff - stot is the bytes new to this session. Every close
	 * contributes, including skip and error.
	 */
	got = recvf.foff;
	from = recvf.soff;
	recvf.toff+=recvf.foff;recvf.stot+=recvf.soff;
	*p2=0;
	if(!cps)
		cps=1;
	cps=(got-from)/cps;
	IFPerl(if((ss=perl_end_recv(what))) {
		if(!*ss)what=FOP_SKIP;
		else xstrcpy(p2,ss,MAX_PATH);});
	fclose(*f);*f=NULL;
	snprintf(p, MAX_PATH, "%s/tmp/%s", cfgs(CFG_INBOUND), recvf.fname);
	if(*p2) {
		if(*p2!='/'&&*p2=='.')	{
			ss=xstrdup(p2);
			snprintf(p2,MAX_PATH,"%s/%s",cfgs(CFG_INBOUND),ss);
			xfree(ss);
		}
	} else snprintf(p2, MAX_PATH, "%s/%s", cfgs(CFG_INBOUND), recvf.fname);
	ut.actime=ut.modtime=recvf.mtime;
	recvf.foff=0;
	switch(what) {
	case FOP_SKIP:
		lunlink(p);
		break;
	case FOP_SUSPEND:
	case FOP_ERROR:
		if(whattype(p)==IS_PKT&&cfgi(CFG_KILLBADPKT))lunlink(p);
		    else utime(p,&ut);
		break;
	case FOP_OK:
		rc=receive_callback?receive_callback(p):0;
		if(rc) {
			/*
			 * Refused freq (and any other callback that eats
			 * the temp). The offer is still acked, so the
			 * return stays FOP_OK. The file did not land in
			 * inbound and is not an accepted receive.
			 */
			lunlink(p);
			kept_ok = 1;
		} else {
			ss=p2+strlen(p2)-1;overwrite=0;
			for(i=cfgsl(CFG_ALWAYSOVERWRITE);i;i=i->next)
			    if(!xfnmatch(i->str,recvf.fname,FNM_PATHNAME))
				overwrite=1;
			while(!overwrite&&!stat(p2, &sb)&&p2[0]) {
				if(sifname(ss)) {
					ss--;
					while('.' == *ss && ss >= p2) ss--;
					if(ss < p2) {
						write_log("can't find suitable name for %s: leaving in temporary directory",p);
						p2[0] = '\x00';
					}
				}
			}
			if(p2[0]) {
				if(overwrite)lunlink(p2);
				if(rename(p, p2)) {
					write_log("can't rename %s to %s: %s",p,p2,strerror(errno));
				} else {
					utime(p2,&ut);chmod(p2,cfgi(CFG_DEFPERM));
					published = 1;
				}
			}
		}
		break;
	}
	/*
	 * Accepted means the rename into inbound succeeded. A failed
	 * rename leaves the temp, stamps it with the protocol time
	 * so a later session can resume it, and is reported as an
	 * error. BinkP then sends M_ERR and drops the session.
	 * M_GOT would tell the sender the file landed.
	 */
	if (what == FOP_OK && published)
		accepted_rcvd++;
	else if (what == FOP_OK && !kept_ok) {
		utime(p, &ut);
		what = FOP_ERROR;
	}
	switch(what) {
		case FOP_SUSPEND: ss="suspended";break;
		case FOP_SKIP: ss="skipped";break;
		case FOP_ERROR: ss="error";break;
		case FOP_OK: ss="ok";break;
		default: ss="";
	}
	if(from)
		write_log("rcvd: %s, %lu bytes (from %lu), %ld cps [%s]",
			recvf.fname, (long) got, (long) from, cps, ss);
	else
		write_log("rcvd: %s, %lu bytes, %ld cps [%s]",
			recvf.fname, (long) got, cps, ss);
	if(what==FOP_SKIP||what==FOP_SUSPEND)skipiftic=what;
	recvf.start=0;recvf.ftot=0;
	rxstatus=0;
	return what;
}

/*
 * ND receive. The file is complete and synced, but it stays under
 * inbound/tmp until the peer proves it saw M_GOT: the next M_FILE
 * or M_EOB. A dropped session leaves the temp, and the sender still
 * has the source, so the batch can be repeated without a hole and
 * without a second copy in inbound.
 *
 * One file is held, and only the fields rxclose() needs. nf, the
 * byte totals and the accepted count stay on the session. The
 * name is a copy: the live recvf is reused for the next offer.
 */
static pfile_t	parked;
static int	have_park;

static int tmp_path(char *dst, size_t dstsz, const char *bn)
{
	if ( !bn || !*bn || !cfgs( CFG_INBOUND ))
		return 0;
	return pathfit( dst, dstsz, cfgs( CFG_INBOUND ), "/tmp/", bn );
}

int rx_tmp_done(const char *bn, off_t size, time_t mtime)
{
	char p[MAX_PATH + 5];
	struct stat sb;

	if ( size < 0 || !tmp_path( p, sizeof( p ), bn ))
		return 0;
	if ( stat( p, &sb ) || !S_ISREG( sb.st_mode ))
		return 0;
	return sb.st_size == size && sb.st_mtime == mtime;
}

/*
 * Copy one finished receive into the hold. Session totals stay
 * on the live session.
 */
static void park_copy(const char *bn, time_t mtime, off_t size, off_t got, off_t from, time_t started)
{
	memset( &parked, 0, sizeof( parked ));
	parked.fname = xstrdup( bn );
	parked.mtime = mtime;
	parked.ftot = (int) size;
	parked.foff = (int) got;
	parked.soff = (int) from;
	parked.start = started;
	have_park = 1;
}

int rxpark(FILE **f)
{
	char p[MAX_PATH + 5];
	struct utimbuf ut;

	if ( have_park || !f || !*f || !recvf.fname )
		return FOP_ERROR;
	if ( fflush( *f ) || fsync( fileno( *f ))) {
		fclose( *f );
		*f = NULL;
		return FOP_ERROR;
	}
	fclose( *f );
	*f = NULL;
	if ( !tmp_path( p, sizeof( p ), recvf.fname ))
		return FOP_ERROR;
	ut.actime = ut.modtime = recvf.mtime;
	utime( p, &ut );
	park_copy( recvf.fname, recvf.mtime, recvf.ftot, recvf.foff, recvf.soff, recvf.start );
	/*
	 * The hold owns this receive. Clear the per-file fields.
	 * nf and the byte totals stay with the session.
	 */
	xfree( recvf.fname );
	recvf.fname = NULL;
	recvf.foff = 0;
	recvf.ftot = 0;
	recvf.soff = 0;
	recvf.start = 0;
	return FOP_OK;
}

/*
 * Hold a complete temp without opening it. Counted when
 * rxunpark() closes it. ttot grows as in rxopen().
 */
int rxhold_name(const char *bn, time_t mtime, off_t size)
{
	if ( have_park || !bn || !*bn )
		return FOP_ERROR;
	if ( recvf.toff + (int) size > recvf.ttot )
		recvf.ttot += (int) size;
	park_copy( bn, mtime, size, size, 0, 0 );
	/* Per-file fields now live only in the hold. */
	xfree( recvf.fname );
	recvf.fname = NULL;
	recvf.foff = 0;
	recvf.ftot = 0;
	recvf.soff = 0;
	recvf.start = 0;
	return FOP_OK;
}

int rxunpark(void)
{
	FILE *f;
	char p[MAX_PATH + 5];
	pfile_t saved;

	if ( !have_park )
		return FOP_OK;
	have_park = 0;
	saved = parked;
	parked.fname = NULL;
	/*
	 * Install this file's fields only. rxclose() adds its bytes
	 * and counts it when the rename into inbound succeeds.
	 */
	if ( !saved.fname || !tmp_path( p, sizeof( p ), saved.fname )) {
		xfree( saved.fname );
		return FOP_ERROR;
	}
	f = fopen( p, "rb" );
	if ( !f ) {
		write_log( "can't reopen %s: %s", p, strerror( errno ));
		xfree( saved.fname );
		return FOP_ERROR;
	}
	xfree( recvf.fname );
	recvf.fname = saved.fname;
	recvf.mtime = saved.mtime;
	recvf.ftot = saved.ftot;
	recvf.foff = saved.foff;
	recvf.soff = saved.soff;
	recvf.start = saved.start;
	return rxclose( &f, FOP_OK );
}

void rxpark_drop(void)
{
	/* Not published. The temp stays for a later session. */
	if ( have_park )
		xfree( parked.fname );
	memset( &parked, 0, sizeof( parked ));
	have_park = 0;
}

/* Temp path of a share-rewritten pkt opened by txopen(); cleared in txclose(). */
static char *share_tx_tmp = NULL;

FILE *txopen(char *tosend, char *sendas)
{
	FILE *f;
	struct stat sb;
	int prevcps = (sendf.start&&(time(NULL)-sendf.start>2))?sendf.cps:(int)(effbaud/10);
	char *tmp = NULL;
	int rewritten = 0;

	if ( !tosend )
	    return NULL;

	if(stat(tosend, &sb)) {
		write_log("can't find file %s", tosend);
		return NULL;
	}
	if(whattype(sendas)==IS_PKT&&sb.st_size==60)return NULL;
	xfree(sendf.fname);
 	sendf.fname=xstrdup(sendas);
	sendf.ftot=sb.st_size;
	sendf.foff=sendf.soff=0;
	sendf.start=time(NULL);
	sendf.mtime = ftime_is_utc ? sb.st_mtime : sb.st_mtime + gmtoff( sendf.start );
	if(sendf.toff+sb.st_size > sendf.ttot) sendf.ttot+=sb.st_size;
	/*
	 * qcc "file N of M". Counted in txclose() when the peer
	 * acks a finished send.
	 */
	sendf.nf++;if(sendf.nf>sendf.allf) sendf.allf++;
	IFPerl({char *p=perl_on_send(tosend);if(p&&!*p)return NULL;
		if(p){xfree(sendf.fname);sendf.fname=xstrdup(p);}});

	/*
	 * Shared-AKA rewrite: open a temp copy with dest/password changed to
	 * the session peer. The original pkt stays on disk until flexecute()
	 * deletes it after a successful send (same idea as binkd in-memory rewrite).
	 */
	if ( whattype( sendas ) == IS_PKT ) {
		f = share_open_rewritten_pkt( tosend, &tmp, &rewritten );
		if ( rewritten ) {
			if ( !f ) {
				xfree( tmp );
				write_log( "share: rewrite failed for %s, not sending unrewritten pkt",
					tosend );
				return NULL;
			}
			xfree( share_tx_tmp );
			share_tx_tmp = tmp;
			if(cfgi(CFG_ESTIMATEDTIME)) {
				write_log("start send: %s, %lu bytes, estimated time %s",
					sendf.fname, (long) sendf.ftot,
					estimatedtime(sendf.ftot,prevcps,effbaud));
			}
			return f;
		}
		xfree( tmp );
	}

	f=fopen(tosend, "rb");
	if(!f) {
		write_log("can't open file %s for reading: %s", tosend,strerror(errno));
		return NULL;
	}
	if(cfgi(CFG_ESTIMATEDTIME)) {
		write_log("start send: %s, %lu bytes, estimated time %s",
			sendf.fname, (long) sendf.ftot, estimatedtime(sendf.ftot,prevcps,effbaud));
	}
	return f;
}

int txclose(FILE **f, int what)
{
	long cps=time(NULL)-sendf.start;
	char *ss;

	if(!f || !*f) return FOP_ERROR;
	sendf.toff+=sendf.foff;sendf.stot+=sendf.soff;

	if(!cps)
		cps=1;
	cps=(sendf.foff-sendf.soff)/cps;
	IFPerl(perl_end_send(what));
	switch(what) {
		case FOP_SUSPEND: ss="suspended";break;
		case FOP_SKIP: ss="skipped";break;
		case FOP_ERROR: ss="error";break;
		case FOP_OK: ss="ok";break;
		default: ss="";
	}
	if(sendf.soff)write_log("sent: %s, %lu bytes (from %lu), %ld cps [%s]",
		sendf.fname, (long) sendf.foff, (long) sendf.soff, cps, ss);
	    else write_log("sent: %s, %lu bytes, %ld cps [%s]",
		sendf.fname, (long) sendf.foff, cps, ss);
	sendf.foff=0;sendf.ftot=0;
	sendf.start=0;
	fclose(*f);*f=NULL;

	/* Drop share rewrite temp; original is handled by flexecute(). */
	if ( share_tx_tmp ) {
		lunlink( share_tx_tmp );
		xfree( share_tx_tmp );
	}
	/* FOP_OK is an acknowledged finished send. FOP_SKIP is not counted. */
	if ( what == FOP_OK )
		accepted_sent++;
	return what;
}

void chatinit(int prot)
{
	xstrcpy(hellostr,"\05\05\05",MAX_STRING);
	strtr(cfgs(CFG_CHATHALLOSTR),'|','\n');strtr(ccs,'$','\a');
	snprintf(hellostr+3,MAX_STRING-7,ccs,rnode->sysop);
	recode_to_remote(hellostr);
	xstrcat(hellostr,"\05\05\05",MAX_STRING);
	chattimer=0;
	chatlg=0;
	qsndbuflen=0;
	*qsnd_buf=0;
	switch(prot) {
		case P_ZEDZAP:
		case P_DIRZAP:
		case P_ZMODEM:
			chatprot=P_ZMODEM;
			break;
		case P_HYDRA:
#ifdef HYDRA8K16K
		case P_HYDRA4:
		case P_HYDRA8:
		case P_HYDRA16:
#endif/*HYDRA8K16K*/
			chatprot=P_HYDRA;
			break;
		case P_JANUS:
			chatprot=P_JANUS;
			break;
#ifdef WITH_BINKP
		case 0:
			if(bink)chatprot=P_BINKP;
#endif
	}
}

int c_devfree(void)
{
	int rc=0;
	switch(chatprot) {
		case P_ZMODEM:
			rc=z_devfree();
			break;
		case P_HYDRA:
			rc=hydra_devfree();
			break;
#ifdef WITH_BINKP
		case P_BINKP:
			rc=binkp_devfree();
#endif
	}
	return rc;
}

int c_devsend(unsigned char *str,unsigned len)
{
	int rc=0;
	switch(chatprot) {
		case P_ZMODEM:
			rc=z_devsend(str,len-1);
			break;
		case P_HYDRA:
			rc=hydra_devsend("CON",str,len);
			break;
#ifdef WITH_BINKP
		case P_BINKP:
			rc=binkp_devsend(str,len);
#endif
	}
	return rc;
}

int chatsend(unsigned char *str)
{
	if(!str||!*str)return 0;
	if(!c_devfree())return 1;
	if(chattimer<2) {
		c_devsend((unsigned char*)hellostr,strlen(hellostr)+1);
		chatlg=chatlog_init(rnode->sysop,
			session_id_addr( ( rnode->options & O_INB ) ? NULL : &ndefaddr ), 0);
		qchat("");
	} else if(*str!=5) {
		xstrcpy( (char*) ubuf, (char*) str, CHAT_BUF);
		recode_to_remote((char*)ubuf);
		if(!c_devsend(ubuf,strlen((char*)ubuf)))return 1;
		if(chatlg)chatlog_write((char*)str,0);
	} else write_log("Chat already opened!");
	chattimer=time(NULL)+TIM_CHAT;
	return 0;
}

void c_devrecv(unsigned char *data,unsigned len)
{
	int i;
	if(!data||!*data||!len)return;
	data[len]=0;
	if(chattimer<2) {
		char *p;
		if(len>5&&data[1]!=5&&(p=strstr((char*)data," * "))&&(strstr(p+3,"lose")||strstr(p+3,"has chat")))return;
		c_devsend((unsigned char*)hellostr,strlen(hellostr));
		chatlg=chatlog_init(rnode->sysop,
			session_id_addr( ( rnode->options & O_INB ) ? NULL : &ndefaddr ), 1);
	}
	recode_to_local((char*)data);
	if(data[strlen((char*)data)-1]==5)data[strlen((char*)data)-1]='\n';
	for(len=i=0;len<=strlen((char*)data);len++)if(data[len]!=5)data[i++]=data[len];
	chattimer=time(NULL)+TIM_CHAT;
	if(chatlg)chatlog_write((char*)data,1);
	qchat((char*)data);
}

void getevt(void)
{
	int i;
	while(qrecvpkt((char*)qrcv_buf)) {
		switch(qrcv_buf[2]) {
			case QR_SKIP:
				rxstatus=RX_SKIP;
				break;
			case QR_REFUSE:
				rxstatus=RX_SUSPEND;
				break;
			case QR_HANGUP:
				tty_gothup = HUP_OPERATOR;
				break;
			case QR_CHAT:
				if(qrcv_buf[3]) {
					xstrcpy((char*)(qsnd_buf+qsndbuflen),(char*)(qrcv_buf+3),CHAT_BUF-qsndbuflen);
					qsndbuflen+=strlen((char*)(qrcv_buf+3));
					if(qsndbuflen>CHAT_BUF-128)qsndbuflen=CHAT_BUF-128;
				    } else {
					i=chatprot;chatprot=-1;
					chatsend(qsnd_buf);
					if(chatlg)chatlog_done();
					chatlg=0;chatprot=i;
					xstrcat((char*)qsnd_buf,"\n * Chat closed\n",CHAT_BUF);
					chatsend(qsnd_buf);
					if(chattimer>1)qlcerase();
					qsndbuflen=0;
					chattimer=1;
				}
				break;
		}
		qsnd_buf[qsndbuflen]=0;
	}
	if(qsndbuflen>0)if(!chatsend(qsnd_buf))qsndbuflen=0;
}

void check_cps(void)
{
	int cpsdelay=cfgi(CFG_MINCPSDELAY),ncps=rnode->realspeed/1000,r=cfgi(CFG_REALMINCPS);
	if(!(sendf.cps=time(NULL)-sendf.start))sendf.cps=1;
	    else sendf.cps=(sendf.foff-sendf.soff)/sendf.cps;
	if(!(recvf.cps=time(NULL)-recvf.start))recvf.cps=1;
	    else recvf.cps=(recvf.foff-recvf.soff)/recvf.cps;
	if(sendf.start&&cfgi(CFG_MINCPSOUT)>0&&(time(NULL)-sendf.start)>cpsdelay&&sendf.cps<(r?cci:cci*ncps)) {
		write_log("mincpsout=%d reached, aborting session",r?cci:cci*ncps);
		tty_gothup = HUP_CPS;
	}
	if(recvf.start&&cfgi(CFG_MINCPSIN)>0&&(time(NULL)-recvf.start)>cpsdelay&&recvf.cps<(r?cci:cci*ncps)) {
		write_log("mincpsin=%d reached, aborting session",r?cci:cci*ncps);
		tty_gothup = HUP_CPS;
	}
	getevt();
}
