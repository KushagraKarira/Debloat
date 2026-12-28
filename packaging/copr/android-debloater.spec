Name:           android-debloater
Version:        2.0.0
Release:        1%{?dist}
Summary:        GTK4/Libadwaita GUI and headless CLI tool to debloat Android devices over ADB

License:        GPL-3.0-or-later
URL:            https://github.com/KushagraKarira/Debloat
Source0:        %{url}/archive/v%{version}/Debloat-%{version}.tar.gz

BuildRequires:  gcc
BuildRequires:  make
BuildRequires:  pkgconfig(gtk4)
BuildRequires:  pkgconfig(libadwaita-1)
BuildRequires:  glib2-devel
BuildRequires:  python3

Requires:       android-tools
Recommends:     curl

%description
Android Debloater is a native Linux desktop and headless terminal (CLI)
application built in C with GTK4 and Libadwaita. It uses ADB (Android Debug
Bridge) to safely uninstall or disable pre-installed bloatware without
requiring root access.

%prep
%autosetup -n Debloat-%{version}

%build
%make_build APP_VERSION=%{version}

%check
make APP_VERSION=%{version} validate
make APP_VERSION=%{version} test

%install
%make_install PREFIX=%{_prefix}

%files
%license LICENSE
%doc README.md
%{_bindir}/debloater
%{_datadir}/debloater/packages.ini
%{_datadir}/applications/com.KushagraKarira.Debloat.desktop
%{_datadir}/metainfo/com.KushagraKarira.Debloat.metainfo.xml
%{_datadir}/icons/hicolor/scalable/apps/com.KushagraKarira.Debloat.svg

%changelog
* Mon Dec 28 2026 Kushagra Karira <https://github.com/KushagraKarira> - 2.0.0-1
- Initial RPM package for Android Debloater 2.0.0
