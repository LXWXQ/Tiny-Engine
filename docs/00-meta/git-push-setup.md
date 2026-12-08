---
id: meta/git-push-setup
title: 推送凭据配置（无 token / 无 SSH key 时怎么办）
type: meta
scope: 新机器、新会话第一次 push 之前；push 报认证失败时
read-when: `git push` 报 could not read Username / Authentication failed / Permission denied (publickey)
size: ~120 行
updated: 2026-12-08
---

# 推送凭据配置

本仓是私有仓库 `LXWXQ/Tiny-Engine`。**这台机器默认没有 GitHub 凭据**：既没有 PAT（personal access token），也没有 SSH 私钥，`git push` 必然失败。这不是代码问题，按下面的顺序处理即可。

## 0. 先诊断是哪一层断了

```powershell
git remote -v                 # 先确认 remote 是 https 还是 ssh
git_account_check             # 插件自带：在线校验 token + 统计 SSH 公钥（不传参数=自动解析）
git_cred_env                  # 打印凭据注入用的环境变量前缀（不含明文）
```

| 报错 | 缺什么 | 走哪条路 |
|---|---|---|
| `could not read Username` / `Authentication failed` | HTTPS 凭据（PAT） | §1 |
| `Permission denied (publickey)` | SSH key，或公钥没加到 GitHub | §2 |
| `Could not resolve host` / 连接超时 | 网络（DNS / 代理 / 22 端口） | §3 |

## 1. HTTPS + PAT（最省事，推荐）

1. GitHub → Settings → Developer settings → Personal access tokens
   - **Fine-grained token**：Repository access 只选 `LXWXQ/Tiny-Engine`，权限只勾 **Contents: Read and write**。
   - 或经典 token：勾 `repo`。
2. 交给插件持久化并当场校验（token 只进插件配置，不进仓库）：

```
git_account_check({ "token": "github_pat_xxx" })
```

3. 之后推送一律走插件工具，凭据自动注入，不用再输：

```
git_commit_push({ "repo": "C:\\Users\\Admin\\Desktop\\Vs code Demo",
                  "message": "docs: …", "paths": "docs/…", "push": true })
```

只想推已有提交：`git_sluice({ "args": "push origin main" })`。

> **不要**用 `git remote set-url origin https://<token>@github.com/...`：token 会明文留在 `.git/config`，也会进 `git remote -v` 的输出。

## 2. SSH key

```
git_gen_ssh_key({ "email": "<你的邮箱>" })     # 私钥不出本机，返回公钥整行
```

把返回的 `ssh-ed25519 AAAA…` 整行加到 GitHub → Settings → **SSH and GPG keys** → New SSH key，然后：

```
git_account_check({ "sshPub": "ssh-ed25519 AAAA…" })   # 顺带持久化
git remote set-url origin git@github.com:LXWXQ/Tiny-Engine.git
ssh -T git@github.com                                   # 出现 "Hi <用户名>!" 即通
```

22 端口被挡时改走 443，`~/.ssh/config`：

```
Host github.com
  HostName ssh.github.com
  Port 443
  User git
```

## 3. 网络不通时的退路

- 先用 API 通道判断「到 GitHub 的 443 通不通」（不依赖 SSH）：`git_api({ "path": "" })` 能列出接口即通；
  `git_clone({ "target": "LXWXQ/Tiny-Engine", "dest": "<目录>" })` 也走 Git Data API。
- 只差推送时把本地历史打成包，换台能上网的机器再推：

```powershell
git bundle create tiny-engine.bundle --all
```

- 内网镜像：`git remote add mirror <内网地址>` 后推 mirror，再择机同步回 GitHub。

## 4. 两个别忘的前提

1. **提交身份**（否则 commit 直接失败）：

```powershell
git config user.name  "LXWXQ"
git config user.email "<你的 GitHub 邮箱或 noreply 邮箱>"
```

2. **pre-push 门禁**：本仓的 pre-push 钩子会跑 `tools\PreCommit.ps1`（当前 15 步，含金标与各 `--dump-*-selftest`）。
   凭据修好后如果 push 被 `[precommit] FAILED: step=…` 拦下，那是代码/文档门禁问题，不是凭据问题，
   按提示补自检或 `tools\Golden.ps1 -BuildDir build-ninja -Only <case> -Update` 生成缺失的金标再推。

## 5. 给新会话的一句话指令

> 这台机器没有 GitHub 凭据：先用 `git_account_check` 诊断，再按需用 `git_gen_ssh_key` 或提供 PAT 走
> `git_commit_push` 推送；网络受限时用 `git_api` / `git_clone` 的 API 通道。

## 6. 常见误判

| 现象 | 其实不是 |
|---|---|
| push 报 `failed to push some refs` + 钩子输出 | 是门禁拦的，凭据没问题 |
| `remote: Repository not found` | PAT 权限没给到该仓库（fine-grained 选错仓库），或账号没有该仓访问权 |
| `Host key verification failed` | 首次连 SSH，`ssh-keyscan github.com >> ~/.ssh/known_hosts` |
| 推送成功但网页看不到 | 推的是别的 remote / 别的分支：`git rev-parse --abbrev-ref HEAD` + `git log origin/main --oneline -1` 核对 |
