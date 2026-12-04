// Upstream x86-64 Linux seed and sources must come from the same revision.
local rev = 'a3ee16f7b51b3ddc38a15a4b46a3c7323b9c81c0';
{
  directory: '/zero-' + rev,
  seed: {
    name: 'bootstrap-zero-seed',
    build: 'install-executable',
    fetch: [{
      filename: 'zero',
      sha256: 'd83bae9beccc2e02dfe55edc4c2bf7ce902d863cb07767d0b2743818e021ca61',
      urls: ['https://raw.githubusercontent.com/magnet-linux/zero/' + rev + '/zero/zero-x86_64'],
    }],
  },
  source: {
    name: 'bootstrap-zero-source',
    build: 'untar',
    fetch: [{
      filename: 'zero-' + rev + '.tar.gz',
      sha256: '43187a251ec4a14cff29108b8122e03390ad3e70f2c53874db6e9afe17595fdd',
      urls: ['https://codeload.github.com/magnet-linux/zero/tar.gz/' + rev],
    }],
  },
}
