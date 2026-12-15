Toontown: Corporate Clash and maybe other games require this patch in Wine.

## proton-named-pipe-metadata-queries.patch

```bash
cd <proton-ge-custom>
patch -Np1 < /path/to/rpc-bridge/patches/proton-named-pipe-metadata-queries.patch
```

## wine-named-pipe-metadata-queries.patch

```bash
cd <wine-tree>
patch -Np1 < /path/to/rpc-bridge/patches/wine-named-pipe-metadata-queries.patch
```
