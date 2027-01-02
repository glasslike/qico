# $Id: Makefile.am,v 1.6 2005/08/23 11:18:18 mitry Exp $
AUTOMAKE_OPTIONS = foreign dist-bzip2 1.5

SUBDIRS = lib src man stuff
EXTRA_DIST = FAQ Changes autogen.sh \
	qico.conf.sample qico.substs.sample qico.passwd.sample \
	qico.spec \
	freebsd/Makefile        freebsd/pkg-install \
	freebsd/pkg-descr       freebsd/pkg-plist

# Bake the configure-time git stamp into the tarball so a git-less
# extract still gets a real date, a -dev build still gets its commit
# abbreviation, and -h/-v still print the repository URL. Not srcdir
# files; they only appear inside $(distdir).
dist-hook:
	if test "$(QICO_SOURCE_DATE)" != unknown && test -n "$(QICO_SOURCE_DATE)"; then \
		echo "$(QICO_SOURCE_DATE)" > "$(distdir)/src/source-date"; \
	fi
	if test -n "$(QICO_GIT_ABBREV)"; then \
		echo "$(QICO_GIT_ABBREV)" > "$(distdir)/src/source-commit"; \
	fi
	if test -n "$(QICO_SOURCE_URL)"; then \
		echo "$(QICO_SOURCE_URL)" > "$(distdir)/src/source-url"; \
	fi

distclean-hook:
	-rm -rf $(top_builddir)/autom4te.cache
