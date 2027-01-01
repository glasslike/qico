# $Id: Makefile.am,v 1.12 2005/08/22 17:21:32 mitry Exp $

sbin_PROGRAMS = qico
bin_PROGRAMS = qctl @QCC@
EXTRA_PROGRAMS = qcc

noinst_HEADERS = binlog.h binlogfmt.h binkp.h charset.h clserv.h crc.h defs.h \
	ftn.h globals.h have.h headers.h hydra.h \
	janus.h ls_zmodem.h \
	mailer.h md5q.h modem.h nodelist.h \
	qcconst.h replace.h share.h slists.h tcp.h timer.h tty.h types.h \
	qconf.x qconf.h qipc.h qslib.h tools.h qcchist.h

EXTRA_DIST = x2c.awk flagparser.stamp flagparser-stamp.sh

# flagparser-checked is a build-directory cookie: make runs the stamp
# check before compiling qico, then leaves the cookie so a second make
# does not repeat the cksum work unless a source or generated file changed.
BUILT_SOURCES = flagparser-checked qconf.c qconf.h flagexp.c flaglex.c
CLEANFILES = flagparser-checked
qico_SOURCES = binlog.c binlogfmt.c call.c clserv.c config.c crc.c daemon.c \
	emsi.c freq.c ftn.c globals.c hydra.c janus.c log.c \
	ls_zglue.c ls_zmodem.c ls_zreceive.c ls_zsend.c main.c md5q.c \
	modem.c nodelist.c outbound.c protfm.c qconf.c qipc.c \
	queue.c qslib.c session.c share.c slists.c tcp.c tools.c tty.c \
	flagexp.y flaglex.l

EXTRA_qico_SOURCES = binkp.c perl.c

# Put Perl and ncurses link flags in LDADD (not LDFLAGS). Modern GNU ld
# drops libraries listed only in LDFLAGS when they are not required by
# preceding objects; that broke qico (Perl) and qcc (ncurses) on Debian 12.
qico_LDADD = @LIBOBJS@ @LIB_MALLOC@ @BINKP_O@ @PERL_O@ @PERLLDFLAGS@
qico_LDFLAGS =
qico_DEPENDENCIES = @BINKP_O@ @PERL_O@

qctl_SOURCES = qctl.c clserv.c md5q.c qslib.c
qctl_LDADD = @LIBOBJS@ @LIB_MALLOC@

qcc_SOURCES = qcc.c clserv.c md5q.c qslib.c
if QCC_BINLOG
qcc_SOURCES += binlogfmt.c crc.c qcchist.c
endif
qcc_LDADD = @LIBOBJS@ @LIB_MALLOC@ @QCCLIBS@
qcc_LDFLAGS =

AM_YFLAGS = -d

perl.o: $(srcdir)/perl.c $(srcdir)/headers.h $(CONFIG_HEADER)
	@echo Compiling perl
	@${COMPILE} @PERLCFLAGS@ -c -o perl.o $(srcdir)/perl.c

qconf.h qconf.c: $(srcdir)/qconf.x $(srcdir)/x2c.awk
	@echo Creating qconf.h and qconf.c
	@${AWK} -F, -f $(srcdir)/x2c.awk $(srcdir)/qconf.x

# Compare flaglex.l / flagexp.y with the shipped generated files. A
# mismatch means the grammar moved and the C in git did not. The build
# stops here instead of compiling a stale parser. flex and bison are
# not required for this check, so a host without those tools still
# learns that the shipped pair is stale.
flagparser-checked: $(srcdir)/flagparser.stamp $(srcdir)/flagparser-stamp.sh \
		$(srcdir)/flaglex.l $(srcdir)/flagexp.y \
		$(srcdir)/flaglex.c $(srcdir)/flagexp.c $(srcdir)/flagexp.h
	$(SHELL) $(srcdir)/flagparser-stamp.sh check
	echo checked > $@

# A missing stamp is a maintainer error, not a cue for make to invent
# one. Print the same rebuild recipe the check script uses.
$(srcdir)/flagparser.stamp:
	@echo "flagparser-stamp.sh: missing $@" >&2
	@echo "The shipped flag lexer/parser does not match flaglex.l and flagexp.y." >&2
	@echo "Install flex and bison, then rebuild the generated files:" >&2
	@echo "  sh src/flagparser-stamp.sh regen" >&2
	@echo "Commit flaglex.c, flagexp.c, flagexp.h and flagparser.stamp together." >&2
	@exit 1

# qico objects that include the generated parser must wait for the check.
flagexp.o flaglex.o: flagparser-checked

# Automake's .y.c / .l.c rules would rebuild the shipped parser when the
# grammar is newer, without writing a new stamp. An explicit rule wins
# over those suffix rules. The stamp check then decides: matching content
# only needs a timestamp touch; a real grammar or C change stops make
# and leaves the files in the tree alone. Refresh the pair only with
# sh src/flagparser-stamp.sh regen.
flagexp.c: $(srcdir)/flagexp.y $(srcdir)/flagparser-stamp.sh $(srcdir)/flagparser.stamp
	$(SHELL) $(srcdir)/flagparser-stamp.sh check
	touch $@

flagexp.h: flagexp.c
	$(SHELL) $(srcdir)/flagparser-stamp.sh check
	touch $@

flaglex.c: $(srcdir)/flaglex.l $(srcdir)/flagparser-stamp.sh $(srcdir)/flagparser.stamp
	$(SHELL) $(srcdir)/flagparser-stamp.sh check
	touch $@

