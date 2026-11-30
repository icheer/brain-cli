// Package config 管理个人配置 config.yaml（含密钥，0600；别名映射在其中的 aliases 段），
// 以及「默认值 < 文件 < 环境变量」的合并。
// 2026-10-26 起原 models.yaml 并入本文件（单文件、单环境变量 BRAIN_CONFIG）。
package config

import (
	"errors"
	"fmt"
	"io/fs"
	"os"
	"path/filepath"
	"runtime"
	"strconv"

	"gopkg.in/yaml.v3"

	"github.com/icheer/brain-cli/internal/i18n"
)

// Config 与 DESIGN.md 2.2 的 config.yaml 一一对应；aliases 段可选（缺省 -m 按字面模型 ID 处理）。
type Config struct {
	BaseURL               string           `yaml:"base_url"`
	APIKey                string           `yaml:"api_key"`
	DefaultModel          string           `yaml:"default_model"`
	TimeoutSeconds        int              `yaml:"timeout_seconds"`
	MaxInputBytes         int64            `yaml:"max_input_bytes"`
	RetryMax              int              `yaml:"retry_max"`
	ModelsCacheTTLSeconds int              `yaml:"models_cache_ttl_seconds"`
	UserAgent             string           `yaml:"user_agent"`                      // 逃生口：个别网关对 UA 取值校验严格时覆盖默认 brain/<version>
	RequireFinishReason   *bool            `yaml:"require_finish_reason,omitempty"` // 流终止判定（DESIGN.md 第 0 节）：nil=严格；显式 false 为逃生口
	Draw                  DrawConfig       `yaml:"draw,omitempty"`                  // 图像生成段（M11），可选；缺省时 draw 报 exit 7 给修复指引
	Decide                DecideConfig     `yaml:"decide,omitempty"`                // 决策段（M12），可选；缺省时 decide 报 exit 7 给修复指引
	Aliases               map[string]Alias `yaml:"aliases,omitempty"`               // 别名 → fallback 链 + 场景标注（DESIGN.md 2.3）
}

// DecideConfig 是 config.yaml 的 decide 段（DESIGN.md 第 0 节「决策模型 decide」行）：
// 克隆 draw 先例但无 type 字段——单方言（TypeSafe wire systemone）无需推断/覆盖。
type DecideConfig struct {
	Model   string `yaml:"model,omitempty"`    // 决策模型 ID（或被 -m 临时覆盖）；必填不回退 default_model
	BaseURL string `yaml:"base_url,omitempty"` // 可选；缺省用顶层 base_url（末尾 /v1 可写可不写）
	APIKey  string `yaml:"api_key,omitempty"`  // 可选；缺省用顶层 api_key
}

// DrawConfig 是 config.yaml 的 draw 段（DESIGN.md 第 0 节「图像生成 draw」行）：
// model 必填（draw 不回退 default_model——chat 语义与生图语义不同）；
// base_url/api_key 可选，缺省兜底顶层同名字段；type 可选覆盖按模型名的协议推断。
type DrawConfig struct {
	Model   string `yaml:"model,omitempty"`    // 生图模型 ID（或被 -m 临时覆盖）
	BaseURL string `yaml:"base_url,omitempty"` // 可选；缺省用顶层 base_url（末尾 /v1、/v1beta 可写可不写）
	APIKey  string `yaml:"api_key,omitempty"`  // 可选；缺省用顶层 api_key
	Type    string `yaml:"type,omitempty"`     // gemini|openai；空=按模型名推断（含 gemini → gemini 原生）
}

// Default 返回代码内默认值（优先级最低）。
func Default() Config {
	return Config{
		TimeoutSeconds:        300,
		MaxInputBytes:         1 << 20, // 1 MiB
		RetryMax:              2,
		ModelsCacheTTLSeconds: 86400,
	}
}

// StrictCompletion 报告是否要求流以非空 finish_reason 收尾：缺省（nil）为严格，
// 只有用户显式写 require_finish_reason: false 才放行不完整流（无环境变量覆盖——这是
// 网关的固有属性，用户应明示声明，不该被一次性环境变量悄悄关掉）。
func (c Config) StrictCompletion() bool {
	return c.RequireFinishReason == nil || *c.RequireFinishReason
}

// Alias 是 config.yaml aliases 段中的一个别名条目：真实模型 fallback 链 + 场景标注（DESIGN.md 2.3）。
type Alias struct {
	Models []string `yaml:"models"` // 前者为主，故障自动切换后者
	Use    string   `yaml:"use"`    // 场景标注，供 brain models 展示
}

// Path 返回 config.yaml 路径；BRAIN_CONFIG 环境变量可指定完整文件路径覆盖。
func Path() (string, error) {
	if p := os.Getenv("BRAIN_CONFIG"); p != "" {
		return p, nil
	}
	return userPath("config.yaml")
}

func userPath(name string) (string, error) {
	dir, err := os.UserConfigDir()
	if err != nil {
		return "", fmt.Errorf("%s: %w", i18n.T("无法定位用户配置目录", "cannot locate user config dir"), err)
	}
	return filepath.Join(dir, "brain", name), nil
}

// FileError 表示配置文件层面的失败（损坏/不可读），归 exit 7 并给出修复入口。
type FileError struct {
	Path string
	Err  error
}

func (e *FileError) Error() string { return fmt.Sprintf("%s: %v", e.Path, e.Err) }

// Load 按「代码默认值 < config.yaml < 环境变量」合并（CLI flags 由 cmd 层最后覆盖）。
// 配置文件不存在不算错误；返回的 warnings 供调用方写 stderr。
func Load() (Config, []string, error) {
	cfg := Default()
	var warnings []string

	p, err := Path()
	if err != nil {
		return cfg, warnings, err
	}
	data, err := os.ReadFile(p)
	switch {
	case err == nil:
		if err := yaml.Unmarshal(data, &cfg); err != nil {
			return cfg, warnings, &FileError{Path: p, Err: fmt.Errorf("%s: %w", i18n.T("YAML 解析失败", "YAML parse failed"), err)}
		}
		// 权限检查：含密钥的文件应保持 0600（DESIGN.md 2.4）
		if runtime.GOOS != "windows" {
			if info, statErr := os.Stat(p); statErr == nil && info.Mode().Perm() != 0o600 {
				warnings = append(warnings, i18n.Tf(
					"config.yaml 权限为 %04o（应为 0600）：chmod 600 %s",
					"config.yaml permission is %04o (should be 0600); fix: chmod 600 %s", info.Mode().Perm(), p))
			}
		}
	case errors.Is(err, fs.ErrNotExist):
		// 未初始化，走调用方的「无配置」引导
	default:
		return cfg, warnings, &FileError{Path: p, Err: err}
	}

	// 环境变量覆盖（一次性使用场景：不落盘、不进 history）
	if v := os.Getenv("BRAIN_BASE_URL"); v != "" {
		cfg.BaseURL = v
	}
	if v := os.Getenv("BRAIN_API_KEY"); v != "" {
		cfg.APIKey = v
	}
	if v := os.Getenv("BRAIN_USER_AGENT"); v != "" {
		cfg.UserAgent = v
	}
	if v := os.Getenv("BRAIN_DEFAULT_MODEL"); v != "" {
		cfg.DefaultModel = v
	}
	if v := os.Getenv("BRAIN_TIMEOUT"); v != "" {
		n, perr := strconv.Atoi(v)
		if perr != nil {
			return cfg, warnings, fmt.Errorf("%s: %w", i18n.T("BRAIN_TIMEOUT 应为秒数", "BRAIN_TIMEOUT should be seconds"), perr)
		}
		cfg.TimeoutSeconds = n
	}
	// draw 段环境变量覆盖（一次性使用场景，与顶层同构）
	if v := os.Getenv("BRAIN_DRAW_MODEL"); v != "" {
		cfg.Draw.Model = v
	}
	if v := os.Getenv("BRAIN_DRAW_BASE_URL"); v != "" {
		cfg.Draw.BaseURL = v
	}
	if v := os.Getenv("BRAIN_DRAW_API_KEY"); v != "" {
		cfg.Draw.APIKey = v
	}
	if v := os.Getenv("BRAIN_DRAW_TYPE"); v != "" {
		cfg.Draw.Type = v
	}
	// decide 段环境变量覆盖（与 draw 同构；无 type——单方言）
	if v := os.Getenv("BRAIN_DECIDE_MODEL"); v != "" {
		cfg.Decide.Model = v
	}
	if v := os.Getenv("BRAIN_DECIDE_BASE_URL"); v != "" {
		cfg.Decide.BaseURL = v
	}
	if v := os.Getenv("BRAIN_DECIDE_API_KEY"); v != "" {
		cfg.Decide.APIKey = v
	}

	// 字段缺失/非法时回退默认值，避免 0 值导致立即超时或拒绝一切输入
	if cfg.TimeoutSeconds <= 0 {
		cfg.TimeoutSeconds = 300
	}
	if cfg.MaxInputBytes <= 0 {
		cfg.MaxInputBytes = 1 << 20
	}
	if cfg.ModelsCacheTTLSeconds <= 0 {
		cfg.ModelsCacheTTLSeconds = 86400
	}
	if cfg.RetryMax < 0 {
		cfg.RetryMax = 0
	}
	return cfg, warnings, nil
}

// Save 原子写入 config.yaml（临时文件 + rename），目录 0700、文件 0600。
func Save(cfg Config) error {
	p, err := Path()
	if err != nil {
		return err
	}
	if err := os.MkdirAll(filepath.Dir(p), 0o700); err != nil {
		return err
	}
	data, err := yaml.Marshal(cfg)
	if err != nil {
		return err
	}
	tmp := p + ".tmp"
	if err := os.WriteFile(tmp, data, 0o600); err != nil {
		return err
	}
	if err := os.Rename(tmp, p); err != nil {
		_ = os.Remove(tmp)
		return err
	}
	return nil
}
