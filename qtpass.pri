# QtPass - GUI for pass
# SPDX-FileCopyrightText: 2014 Anne Jan Brouwer

VERSION    = 2.0.0

CONFIG(coverage) {
	QMAKE_LFLAGS += --coverage
	QMAKE_CXXFLAGS += --coverage
}

CONFIG(debug, debug|release) {
    !msvc:QMAKE_CXXFLAGS += -g -c -Wall -O0
    QMAKE_LFLAGS += -O0
}

lessThan(QT_MAJOR_VERSION, 6): error("QtPass 2.x requires Qt 6.8 or newer (Qt 5 support ended with 1.8)")
equals(QT_MAJOR_VERSION, 6):lessThan(QT_MINOR_VERSION, 8): error("QtPass 2.x requires Qt 6.8 or newer")
QT += widgets

# The build honours the usual variables from the environment, as a build
# that a distribution or a user wraps expects: CC, CXX, CPPFLAGS, CFLAGS,
# CXXFLAGS and LDFLAGS. Given on the qmake command line (QMAKE_CXX=...,
# QMAKE_CXXFLAGS+=...) they work as before, and a compiler chosen there wins:
# CC and CXX replace only the mkspec's own default (gcc, g++, clang and so on).
!msvc {
    ENV_CC = $$(CC)
    ENV_CXX = $$(CXX)
    !isEmpty(ENV_CC) {
        equals(QMAKE_CC, gcc)|equals(QMAKE_CC, clang)|equals(QMAKE_CC, cc): \
            QMAKE_CC = $$ENV_CC
    }
    !isEmpty(ENV_CXX) {
        equals(QMAKE_CXX, g++)|equals(QMAKE_CXX, clang++)|equals(QMAKE_CXX, c++): \
            QMAKE_CXX = $$ENV_CXX
        equals(QMAKE_LINK, g++)|equals(QMAKE_LINK, clang++)|equals(QMAKE_LINK, c++): \
            QMAKE_LINK = $$ENV_CXX
    }
    # One flag per list element, so that contains() below sees each of them:
    # an environment variable comes in as one string.
    ENV_CPPFLAGS = $$(CPPFLAGS)
    ENV_CFLAGS = $$(CFLAGS)
    ENV_CXXFLAGS = $$(CXXFLAGS)
    ENV_LDFLAGS = $$(LDFLAGS)
    QMAKE_CFLAGS += $$split(ENV_CPPFLAGS, " ") $$split(ENV_CFLAGS, " ")
    QMAKE_CXXFLAGS += $$split(ENV_CPPFLAGS, " ") $$split(ENV_CXXFLAGS, " ")
    QMAKE_LFLAGS += $$split(ENV_LDFLAGS, " ")
}

# Hardening for a release build on Linux, which a plain qmake build did not
# get (distribution packages add their own): a stack protector (Qt's own
# stack_protector_strong feature has the flag for QNX only), glibc's
# checked string and memory functions, and full RELRO, so the relocation
# table is read-only before main() starts. Position-independent executables
# are the compilers' default. _FORTIFY_SOURCE needs optimisation and gets in
# the way of AddressSanitizer, so not for debug or sanitizer builds (also
# not when the flags, from the environment above or the qmake command line,
# ask for a sanitizer). A level the flags or DEFINES already set (a
# distribution's 3, say, also as -Wp,-D_FORTIFY_SOURCE=3) is left as it is;
# otherwise -U first, so the compiler's own default does not clash with 2.
SANITIZER_FLAGS = $$QMAKE_CFLAGS $$QMAKE_CXXFLAGS $$QMAKE_LFLAGS
# The macro by its exact name: -D or -U, alone or inside -Wp,..., also with
# the name as a separate argument (-D _FORTIFY_SOURCE=3, -Wp,-D,_FORTIFY...);
# and in DEFINES. The release variables count too.
FORTIFY_FLAG = "(-Wp,([^,]*,)*)?(-[DU],?)?_FORTIFY_SOURCE(=[^,]*)?(,.*)?"
FORTIFY_DEFINE = "_FORTIFY_SOURCE(=.*)?"
FORTIFY_SET =
for(flags, $$list(QMAKE_CXXFLAGS QMAKE_CXXFLAGS_RELEASE)) {
    contains($$flags, $$FORTIFY_FLAG): FORTIFY_SET = yes
}
for(defines, $$list(DEFINES DEFINES_RELEASE)) {
    contains($$defines, $$FORTIFY_DEFINE): FORTIFY_SET = yes
}
linux:!android:!CONFIG(debug, debug|release) {
    clang|gcc {
        QMAKE_CFLAGS += -fstack-protector-strong
        QMAKE_CXXFLAGS += -fstack-protector-strong
        !sanitizer:!contains(SANITIZER_FLAGS, -fsanitize=.*):isEmpty(FORTIFY_SET): \
            QMAKE_CXXFLAGS += -U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=2
        QMAKE_LFLAGS += -Wl,-z,relro -Wl,-z,now
    }
}

clang|gcc:QMAKE_CXXFLAGS_WARN_ON += -Wno-unknown-pragmas
# GCC 16 reports Qt's own headers (qchar.h, qbitarray.h, met through
# libstdc++'s range_access.h) under -Wsfinae-incomplete: dozens of warnings
# per file, none in QtPass. Older GCC and clang do not know the flag.
gcc:!clang:greaterThan(QMAKE_GCC_MAJOR_VERSION, 15): \
    QMAKE_CXXFLAGS_WARN_ON += -Wno-sfinae-incomplete

# Android forbids System V shared memory (seccomp kills the app on shmget,
# which QSharedMemory uses), and an Android app runs as one instance anyway.
android: CONFIG *= nosingleapp

# In-process OpenPGP through RNP (librnp), for a backend that needs no gpg
# binary (#2005). Off by default: qmake6 CONFIG+=rnp.
rnp {
    CONFIG    += link_pkgconfig
    PKGCONFIG += librnp
    DEFINES   += QTPASS_HAVE_RNP
}

nosingleapp {
    DEFINES += SINGLE_APP=0
} else {
    QT      += network
    DEFINES += SINGLE_APP=1
}

DEFINES += "VERSION=\"\\\"$$VERSION\\\"\""
# 64-bit off_t and ino_t on 32-bit builds: with a 32-bit struct stat, fstat()
# fails with EOVERFLOW for an inode number that does not fit, and the staged
# write cannot then tell the file it wrote from another one.
unix:DEFINES += _FILE_OFFSET_BITS=64
# Enforce range-for over Qt's foreach/Q_FOREACH across src, main and tests.
DEFINES += QT_NO_FOREACH

CODECFORSRC     = UTF-8
CODECFORTR      = UTF-8

# Reproducible builds: rcc's default format embeds the mtime of every input
# file in the generated source, so two builds of the same tree differ. Format
# version 1 leaves the timestamps out. Carried by Debian as
# 02-make-reproducible.patch since 2019.
QMAKE_RESOURCE_FLAGS += --format-version 1

macx {
    QMAKE_MAC_SDK = macosx
    QT += svg
    CONFIG += app_bundle
}

isEmpty(QMAKE_LRELEASE) {
    win32|os2:QMAKE_LRELEASE = $$[QT_INSTALL_BINS]\\lrelease.exe
    else:QMAKE_LRELEASE = $$[QT_INSTALL_BINS]/lrelease
    unix {
        !exists($$QMAKE_LRELEASE) { QMAKE_LRELEASE = lrelease-qt6 }
    } else {
        !exists($$QMAKE_LRELEASE) { QMAKE_LRELEASE = lrelease }
    }
}

isEmpty(QMAKE_LUPDATE) {
    win32|os2:QMAKE_LUPDATE = $$[QT_INSTALL_BINS]\\lupdate.exe
    else:QMAKE_LUPDATE = $$[QT_INSTALL_BINS]/lupdate
    unix {
        !exists($$QMAKE_LUPDATE) { QMAKE_LUPDATE = lupdate-qt6 }
    } else {
        !exists($$QMAKE_LUPDATE) { QMAKE_LUPDATE = lupdate }
    }
}

win32 {
    # qmake writes the resource script itself: the icon plus a VERSIONINFO
    # block built from VERSION and these. Code signing (SignPath) checks the
    # product name and version of the signed qtpass.exe, so both must be set.
    RC_ICONS = $$PWD/artwork/icon.ico
    QMAKE_TARGET_PRODUCT = QtPass
    QMAKE_TARGET_DESCRIPTION = QtPass
    QMAKE_TARGET_COMPANY = IJhack
    QMAKE_TARGET_COPYRIGHT = "Copyright (C) 2014-2026 IJhack"
    static {
        QMAKE_LFLAGS += -static-libgcc -static-libstdc++
    }
    gcc:QMAKE_LFLAGS += -Wl,--dynamicbase -Wl,--nxcompat
    msvc:QMAKE_LFLAGS += /DYNAMICBASE /NXCOMPAT
    LIBS    += -lmpr -lbcrypt -ladvapi32
} else:macx {
    # $$PWD is the directory of this .pri, i.e. the repository root, whatever
    # sub-project includes it. $$(PWD) was the shell's working directory, which
    # is why every sub-project used to need its own copy of qtpass.plist and
    # a symlinked artwork/.
    ICON = $$PWD/artwork/icon.icns
    QMAKE_INFO_PLIST = $$PWD/qtpass.plist
} else:bsd {
    LIBS += -L/usr/local/lib
}
