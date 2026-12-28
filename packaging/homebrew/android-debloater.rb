class AndroidDebloater < Formula
  desc "Native GTK4/Libadwaita and CLI Android debloater using ADB"
  homepage "https://github.com/KushagraKarira/Debloat"
  url "https://github.com/KushagraKarira/Debloat/archive/refs/tags/v2.0.0.tar.gz"
  license "GPL-3.0-or-later"
  head "https://github.com/KushagraKarira/Debloat.git", branch: "master"

  depends_on "pkg-config" => :build
  depends_on "gtk4"
  depends_on "libadwaita"
  depends_on "android-platform-tools" => :recommended

  def install
    system "make", "APP_VERSION=#{version}", "PREFIX=#{prefix}"
    system "make", "APP_VERSION=#{version}", "PREFIX=#{prefix}", "install"
  end

  test do
    assert_match version.to_s, shell_output("#{bin}/debloater --version")
  end
end
