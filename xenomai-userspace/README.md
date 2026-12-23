# Xenomai 3.2.9 用户态（Cobalt / SMP / AArch64）

本目录不包含上游 Xenomai 源码副本或任何编译产物，而是提供：

- 上游源码获取方式与已验证源码的文件级 SHA-256 清单；
- 验证过的交叉编译配置参数与一键编译脚本（`../scripts/build_xenomai_userspace.sh`）；
- 安装/部署文件清单；
- 通用实时运行环境 rootfs 配置示例。

## 上游源码

- 项目：Xenomai 3（Cobalt 双内核用户态库与工具）
- 版本：`3.2.9`
- 上游仓库：`https://gitlab.com/Xenomai/xenomai3/xenomai.git`
- 标签：`v3.2.9`

验证所用的本地 3.2.9 源码相对上游标签没有源码修改；仅构建时由 `scripts/bootstrap` 生成 autotools 输出文件。因此不需要额外维护用户态源码补丁。`source-manifest.sha256` 列出了验证源码树中除 `.git` 外的全部文件哈希，可用于核对上游标签导出的文件内容：

```bash
# 在 Xenomai 3.2.9 源码根目录执行
sha256sum -c /path/to/share_github/xenomai-userspace/source-manifest.sha256
```

获取源码（需要联网时）：

```bash
git clone --depth 1 --branch v3.2.9 \
  https://gitlab.com/Xenomai/xenomai3/xenomai.git xenomai-3.2.9
```

> 注：以上为上游 Git 仓库获取方式；如需使用官方源码归档包，请按 `XENOMAI_SRC` 指向解压后的源码目录。离线环境可直接复用已有的 Xenomai 3.2.9 源码树。

## 构建参数

验证配置见 `config/configure-args.txt`：

```text
--build=x86_64-pc-linux-gnu
--host=aarch64-linux-gnu
--with-core=cobalt
--enable-smp
--prefix=/usr/xenomai
```

- 交叉编译器：`CROSS_COMPILE=aarch64-linux-gnu-`
- 安装布局：`/usr/xenomai/{bin,sbin,lib,include,etc,share,demo}`
- 生成的关键库：`libcobalt.so.2`、`libcopperplate.so.0`、`libalchemy.so.0`、`libanalogy.so.1`、`libmodechk`、`libsmokey`、`libtrank`、`libpsos`、`libvxworks` 等；工具包括 `xeno-config`、`latency`、`smokey`、`rtifconfig`、`rtnet`、`clocktest`、`switchtest` 等。
- 目标板上的 `xeno-config` 默认编译器可能需要从交叉工具链名称改为本机 `gcc`，可在编译脚本中用 `XENO_CONFIG_NATIVE_CC=gcc` 指定（默认 `gcc`）。

## 一键交叉编译

```bash
XENOMAI_SRC=/path/to/xenomai-3.2.9 \
CROSS_COMPILE=aarch64-linux-gnu- \
./scripts/build_xenomai_userspace.sh
```

脚本默认在仓库外部的 `build/xenomai/{build,dest}`（可用 `XENOMAI_BUILD`、`XENOMAI_STAGE` 覆盖）进行树外构建，不修改源码树；完成后校验 `xeno-config --prefix`、`--core`、`--version`，并打印 `DESTDIR` 路径。

## 部署清单

- `deployment-manifest.txt`：验证安装树中 `/usr/xenomai` 下的文件与符号链接清单（相对路径，不含二进制内容）。
- 将 `DESTDIR/usr/xenomai` 部署到目标 rootfs 的 `/usr/xenomai` 后，安装 `rootfs-configs/` 中的动态库搜索路径、实时限制、debugfs 挂载与性能定频脚本。

## rootfs-configs

| 文件 | 目标路径 | 作用 |
|---|---|---|
| `etc/ld.so.conf.d/xenomai-cobalt.conf` | `/etc/ld.so.conf.d/xenomai-cobalt.conf` | 将 `/usr/xenomai/lib` 加入动态链接器搜索路径 |
| `etc/security/limits.d/90-xenomai-rt.conf` | `/etc/security/limits.d/90-xenomai-rt.conf` | 允许 root 会话锁定内存与设置实时优先级 |
| `etc/profile.d/xenomai-path.sh` | `/etc/profile.d/xenomai-path.sh` | 将 `/usr/xenomai/bin`、`/usr/xenomai/sbin` 加入 `PATH` |
| `etc/systemd/system/sys-kernel-debug.mount` | `/etc/systemd/system/sys-kernel-debug.mount` | 挂载 debugfs 到 `/sys/kernel/debug`（如系统尚未自动挂载） |
| `usr/local/sbin/xenomai-rt-performance.sh` | `/usr/local/sbin/xenomai-rt-performance.sh` | `apply/restore/status` 统一切换与恢复 cpufreq `performance` 定频，保存原始 governor |

所有 rootfs 配置均采用通用的 `xenomai-rt` 命名，不包含任何业务工程名称。安装示例见 `rootfs-configs/README.md`。
