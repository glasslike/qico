#!/bin/sh
# Keep the shipped flag parser in step with flaglex.l and flagexp.y.
#
# qico stores the flex/bison output in git so a host without those tools
# can still compile. make itself only rebuilds a generated file when the
# source is newer, and a checkout usually gives every file the same
# timestamp. A grammar edit can therefore sit next to an old flagexp.c
# and the compiler will silently use the old parser.
#
# This script records POSIX cksum values for the two sources and the
# three generated files in flagparser.stamp. "check" is run by make
# before qico is compiled. A mismatch stops the build. "regen" is the
# only supported way to refresh the generated files: it runs flex and
# bison, then writes a new stamp. cksum is used because it is POSIX and
# exists on the Linux and BSD targets; the digest is taken from stdin so
# the stamp does not depend on the path name.
#
# Usage, from any directory:
#   sh src/flagparser-stamp.sh check
#   sh src/flagparser-stamp.sh regen

set -eu

srcdir=`dirname "$0"`
cd "$srcdir"

stamp=flagparser.stamp
sources="flaglex.l flagexp.y"
generated="flaglex.c flagexp.c flagexp.h"
all_files="$sources $generated"

# Print "crc bytecount" for one file. Reading stdin keeps cksum from
# appending the file name, which would otherwise differ between
# "src/flagexp.y" and "flagexp.y".
file_sum() {
	cksum < "$1" | awk '{ print $1 " " $2 }'
}

# Write the stamp for the files that are on disk now. regen calls this
# after flex and bison finish; a release tarball already contains the
# stamp that matches the shipped generated files.
write_stamp() {
	tmp=${stamp}.tmp
	{
		echo "# POSIX cksum of the flag lexer/parser sources and the"
		echo "# generated files. make compares this stamp before compiling"
		echo "# qico. Refresh it only with: sh src/flagparser-stamp.sh regen"
		for f in $all_files; do
			if test ! -f "$f"; then
				echo "flagparser-stamp.sh: missing $f" >&2
				exit 1
			fi
			echo "$f `file_sum "$f"`"
		done
	} > "$tmp"
	mv -f "$tmp" "$stamp"
}

# Fail with a rebuild recipe. The message is the same whether a source
# changed, a generated file was edited, or the stamp is missing.
fail_mismatch() {
	echo "flagparser-stamp.sh: $1" >&2
	echo "The shipped flag lexer/parser does not match flaglex.l and flagexp.y." >&2
	echo "Install flex and bison, then rebuild the generated files:" >&2
	echo "  sh src/flagparser-stamp.sh regen" >&2
	echo "Commit flaglex.c, flagexp.c, flagexp.h and flagparser.stamp together." >&2
	exit 1
}

# Compare every recorded cksum with the file now on disk. The stamp is
# the authority for "these generated files were produced from these
# sources". Timestamps are ignored on purpose.
check_stamp() {
	if test ! -f "$stamp"; then
		fail_mismatch "missing $stamp"
	fi
	for f in $all_files; do
		if test ! -f "$f"; then
			fail_mismatch "missing $f"
		fi
		want=`awk -v name="$f" '$1 == name { print $2 " " $3; exit }' "$stamp"`
		if test -z "$want"; then
			fail_mismatch "$stamp has no entry for $f"
		fi
		got=`file_sum "$f"`
		if test "$got" != "$want"; then
			fail_mismatch "$f checksum $got does not match stamp $want"
		fi
	done
}

# Rebuild the lexer and parser with the same tools automake would use,
# then stamp the result. Both generators must be present: a half rebuild
# would leave flaglex.c and flagexp.h from different runs.
regen() {
	if ! command -v flex >/dev/null 2>&1; then
		echo "flagparser-stamp.sh: flex is required to regenerate the scanner" >&2
		exit 1
	fi
	if ! command -v bison >/dev/null 2>&1; then
		echo "flagparser-stamp.sh: bison is required to regenerate the parser" >&2
		exit 1
	fi
	# bison -y -d is the automake rule (AM_YFLAGS = -d). It writes
	# y.tab.c and y.tab.h, which are then renamed to the shipped names.
	bison -y -d flagexp.y
	mv -f y.tab.c flagexp.c
	mv -f y.tab.h flagexp.h
	flex -o flaglex.c flaglex.l
	rm -f y.output flagexp.output
	write_stamp
	echo "flagparser-stamp.sh: regenerated flaglex.c, flagexp.c, flagexp.h and $stamp"
}

case "${1:-check}" in
check)
	check_stamp
	;;
regen)
	regen
	;;
*)
	echo "usage: sh src/flagparser-stamp.sh check|regen" >&2
	exit 1
	;;
esac
