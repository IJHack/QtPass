# This is an initial attempt to create a RPM spec file for qtpass. Tested on Fedora 23.
# Replace the Version number with the current version number (at the time of writing 1.0.5.1)
# Check qtpass.pro for the current version.
# After that
#  tar cvfz qtpass-1.5.1.tar.gz qtpass-1.5.1
#  rpmbuild -tb qtpass-1.5.1.tar.gz
# This should probably be part of a release process.

Name: qtpass
Version: 1.8.6
Release: 1%{?dist}
Summary: QtPass is a multi-platform GUI for pass, the standard unix password manager.
License: GPLv3
URL:	https://qtpass.org/
Source0: %{name}-%{version}.tar.gz

BuildRequires: qt5-qtbase-devel
BuildRequires: qt5-linguist
BuildRequires: desktop-file-utils
BuildRequires: xdg-utils
Requires: pass
Requires: qt6-qtbase

%description
QtPass is a GUI for pass, the standard unix password manager.
Features:
 - Using pass or git and gpg2 directly
 - Configurable shoulder surfing protection options
 - Cross platform: Linux, BSD, OS X and Windows
 - Per-folder user selection for multi recipient encryption
 - Multiple profiles

%prep
%setup -q

%build
qmake-qt5 PREFIX=%{buildroot}/%{_bindir}
make %{?_smp_mflags}

%install
%make_install
install -Dm 0644 artwork/icon.png %{buildroot}%{_datadir}/icons/hicolor/64x64/apps/qtpass-icon.png
desktop-file-install --dir=%{buildroot}%{_datadir}/applications qtpass.desktop

%files
%doc
%{_bindir}/*
%{_datadir}/applications/qtpass.desktop
%{_datadir}/icons/hicolor/64x64/apps/qtpass-icon.png

%post
/bin/touch --no-create %{_datadir}/icons/hicolor &>/dev/null || :

%postun
if [ $1 -eq 0 ] ; then
    /bin/touch --no-create %{_datadir}/icons/hicolor &>/dev/null
    /usr/bin/gtk-update-icon-cache %{_datadir}/icons/hicolor &>/dev/null || :
fi

%posttrans
/usr/bin/gtk-update-icon-cache %{_datadir}/icons/hicolor &>/dev/null || :

%changelog
* Tue Dec 29 2026 Anne Jan Brouwer <qtpass@annejan.com> 1.8.6
- Updated QtPass

* Mon Nov 30 2026 Anne Jan Brouwer <qtpass@annejan.com> 1.8.5
- Updated QtPass

* Mon Oct 26 2026 Anne Jan Brouwer <qtpass@annejan.com> 1.8.4
- Updated QtPass

* Tue Oct 06 2026 Anne Jan Brouwer <qtpass@annejan.com> 1.8.3
- Updated QtPass

* Thu Sep 24 2026 Anne Jan Brouwer <qtpass@annejan.com> 1.8.2
- Updated QtPass

* Tue Sep 15 2026 Anne Jan Brouwer <qtpass@annejan.com> 1.8.1
- Updated QtPass

* Sun Sep 13 2026 Anne Jan Brouwer <qtpass@annejan.com> 1.8.0
- Updated QtPass

* Tue Mar 20 2026 Anne Jan Brouwer <qtpass@annejan.com> 1.5.0
- Updated QtPass

* Tue Jan 26 2016 Anne Jan Brouwer <qtpass@annejan.com> 1.1.0
- Updated spec to latest version

* Wed Dec 30 2015 Andrew DeMaria <lostonamountain@gmail.com> 1.0.5.1-2
- Added desktop/icon resources
- Added required build deps for a clean build

* Tue Dec 01 2015 Bram Vandoren <bram.vandoren@ster.kuleuven.be> - 1.0.5-1
- Initial RPM spec
