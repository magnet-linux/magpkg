// Shared release pins for the private bootstrap and public system builds.
local pins = {
  'libarchive-3.8.9': {
    url: 'https://www.libarchive.org/downloads/libarchive-3.8.9.tar.xz',
    sha256: '888c934f9d95648ecb9163dc8e23ab80a476ecb81a8f1154704a227b5b676dde',
  },
  'musl-fts-1.2.7': {
    url: 'https://codeload.github.com/void-linux/musl-fts/tar.gz/refs/tags/v1.2.7',
    filename: 'musl-fts-1.2.7.tar.gz',
    sha256: '49ae567a96dbab22823d045ffebe0d6b14b9b799925e9ca9274d47d26ff482a6',
  },
  'sqlite-autoconf-3510200': {
    url: 'https://www.sqlite.org/2026/sqlite-autoconf-3510200.tar.gz',
    sha256: 'fbd89f866b1403bb66a143065440089dd76100f2238314d92274a082d4f2b7bb',
  },
  'zstd-1.5.7': {
    url: 'https://github.com/facebook/zstd/releases/download/v1.5.7/zstd-1.5.7.tar.gz',
    sha256: 'eb33e51f49a15e023950cd7825ca74a4a2b43db8354825ac24fc1b7ee09e6fa3',
  },
  'musl-1.2.5': {
    url: 'https://musl.libc.org/releases/musl-1.2.5.tar.gz',
    sha256: 'a9a118bbe84d8764da0ea0d28b3ab3fae8477fc7e4085d90102b8596fc7c75e4',
  },
  'busybox-1.38.0': {
    url: 'https://busybox.net/downloads/busybox-1.38.0.tar.bz2',
    sha256: '34f9ea6ff8636f2c9241153b9114eefa9e65674a45318ae1ef95bb5f31c53bb2',
  },
  'bzip2-1.0.8': {
    url: 'https://sourceware.org/pub/bzip2/bzip2-1.0.8.tar.gz',
    sha256: 'ab5a03176ee106d3f0fa90e381da478ddae405918153cca248e682cd0c4a2269',
  },
  'oksh-7.9': {
    url: 'https://codeload.github.com/ibara/oksh/tar.gz/15f69e430e27eebee4dd9eb5c1fd570804ab15bd',
    sha256: 'bd35eff59e5354f5c1f145e6f7c3e0bd87bad872bba7c28c6aa4304177373c6e',
    filename: 'oksh-7.9.tar.gz',
  },
  'make-4.2.1': {
    url: 'https://mirrors.kernel.org/gnu/make/make-4.2.1.tar.gz',
    sha256: 'e40b8f018c1da64edd1cc9a6fce5fa63b2e707e404e20cad91fbae337c98a5b7',
  },
  'binutils-2.40': {
    url: 'https://mirrors.kernel.org/gnu/binutils/binutils-2.40.tar.xz',
    sha256: '0f8a4c272d7f17f369ded10a4aca28b8e304828e95526da482b0ccc4dfc9d8e1',
  },
  'sed-4.9': {
    url: 'https://mirrors.kernel.org/gnu/sed/sed-4.9.tar.xz',
    sha256: '6e226b732e1cd739464ad6862bd1a1aba42d7982922da7a53519631d24975181',
  },
  'diffutils-3.10': {
    url: 'https://mirrors.kernel.org/gnu/diffutils/diffutils-3.10.tar.xz',
    sha256: '90e5e93cc724e4ebe12ede80df1634063c7a855692685919bfe60b556c9bd09e',
  },
  'm4-1.4.19': {
    url: 'https://mirrors.kernel.org/gnu/m4/m4-1.4.19.tar.xz',
    sha256: '63aede5c6d33b6d9b13511cd0be2cac046f2e70fd0a07aa9573a04a82783af96',
  },
  'gcc-4.7.4': {
    url: 'https://mirrors.kernel.org/gnu/gcc/gcc-4.7.4/gcc-4.7.4.tar.bz2',
    sha256: '92e61c6dc3a0a449e62d72a38185fda550168a86702dea07125ebd3ec3996282',
  },
  'gmp-4.3.2': {
    url: 'https://gcc.gnu.org/pub/gcc/infrastructure/gmp-4.3.2.tar.bz2',
    sha256: '936162c0312886c21581002b79932829aa048cfaf9937c6265aeaa14f1cd1775',
  },
  'mpfr-2.4.2': {
    url: 'https://gcc.gnu.org/pub/gcc/infrastructure/mpfr-2.4.2.tar.bz2',
    sha256: 'c7e75a08a8d49d2082e4caee1591a05d11b9d5627514e678f02d66a124bcf2ba',
  },
  'mpc-0.8.1': {
    url: 'https://gcc.gnu.org/pub/gcc/infrastructure/mpc-0.8.1.tar.gz',
    sha256: 'e664603757251fd8a352848276497a4c79b7f8b21fd8aedd5cc0598a38fee3e4',
  },
  'gcc-9.5.0': {
    url: 'https://mirrors.kernel.org/gnu/gcc/gcc-9.5.0/gcc-9.5.0.tar.xz',
    sha256: '27769f64ef1d4cd5e2be8682c0c93f9887983e6cfd1a927ce5a0a2915a95cf8f',
  },
  'gmp-6.1.0': {
    url: 'https://gcc.gnu.org/pub/gcc/infrastructure/gmp-6.1.0.tar.bz2',
    sha256: '498449a994efeba527885c10405993427995d3f86b8768d8cdf8d9dd7c6b73e8',
  },
  'mpfr-3.1.4': {
    url: 'https://gcc.gnu.org/pub/gcc/infrastructure/mpfr-3.1.4.tar.bz2',
    sha256: 'd3103a80cdad2407ed581f3618c4bed04e0c92d1cf771a65ead662cc397f7775',
  },
  'mpc-1.0.3': {
    url: 'https://gcc.gnu.org/pub/gcc/infrastructure/mpc-1.0.3.tar.gz',
    sha256: '617decc6ea09889fb08ede330917a00b16809b8db88c29c31bfbb49cbf88ecc3',
  },
  'gcc-16.2.0': {
    url: 'https://mirrors.kernel.org/gnu/gcc/gcc-16.2.0/gcc-16.2.0.tar.xz',
    sha256: 'e6738e29597f733270731aa90600f37ffdc045079dfc27ec7e8192cc81085c3e',
  },
  'gmp-6.3.0': {
    url: 'https://gcc.gnu.org/pub/gcc/infrastructure/gmp-6.3.0.tar.bz2',
    sha256: 'ac28211a7cfb609bae2e2c8d6058d66c8fe96434f740cf6fe2e47b000d1c20cb',
  },
  'mpfr-4.2.2': {
    url: 'https://gcc.gnu.org/pub/gcc/infrastructure/mpfr-4.2.2.tar.bz2',
    sha256: '9ad62c7dc910303cd384ff8f1f4767a655124980bb6d8650fe62c815a231bb7b',
  },
  'mpc-1.3.1': {
    url: 'https://gcc.gnu.org/pub/gcc/infrastructure/mpc-1.3.1.tar.gz',
    sha256: 'ab642492f5cf882b74aa0cb730cd410a81edcdbec895183ce930e706c1c759b8',
  },
} + (import 'rust/sources.libsonnet');
function(name)
local pin = pins[name];
local parts = std.split(pin.url, '/');
{
  name: name + '-source',
  build: 'untar',
  fetch: [{
    filename: std.get(pin, 'filename', parts[std.length(parts) - 1]),
    sha256: pin.sha256,
    urls: [pin.url],
  }],
}
