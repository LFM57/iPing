# Maintainer: Your Name <you@example.com>
pkgname=iping
pkgver=0.1.0
pkgrel=1
pkgdesc='Internal Ping — measure local Linux process/thread responsiveness via ptrace interrupts'
arch=('x86_64' 'aarch64')
url='https://github.com/example/iping'
license=('MIT')
depends=('glibc')
# Replace with a release tarball URL and sha256sums when publishing to AUR.
source=()
sha256sums=()

build() {
    cd "$startdir"
    make CFLAGS="$CFLAGS" LDFLAGS="$LDFLAGS"
}

check() {
    cd "$startdir"
    make test
}

package() {
    cd "$startdir"
    make DESTDIR="$pkgdir" PREFIX=/usr install
}
