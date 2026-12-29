.PHONY: all xdebug xbit xentry xloc xsva xcov xwaveform dist dist-xdebug dist-xcov dist-clean dist-clean-toolchain clean install-all-skill remove-legacy-xverif-skills install-xverif-skill install-xverif-admin-skill install-xwiki-skill install-x-npi-skill install-xsimdebug-skill _install-agent-skill coverage-fast coverage-full coverage-check

CONDA_PYTHON = $(abspath .conda-xverif/bin/python)
PYTHON ?= $(if $(wildcard $(CONDA_PYTHON)),$(CONDA_PYTHON),python3)
XVERIF_DIST_DIR ?= $(abspath dist)
TOOLCHAIN_ID ?= default
DIST_TOOLCHAIN_DIR = $(abspath $(XVERIF_DIST_DIR))/$(TOOLCHAIN_ID)
SKIP_UCAPI_ABI_CHECK ?= 0

all: xdebug xbit xentry xloc xsva xcov xwaveform

xdebug:
	$(MAKE) -C xdebug

xbit:
	$(MAKE) -C xbit

xentry:
	$(MAKE) -C xentry

xloc:
	$(MAKE) -C xloc

xsva:
	$(MAKE) -C xsva

xcov:
	$(MAKE) -C xcov

xwaveform:
	$(MAKE) -C xwaveform

dist-xdebug:
	$(MAKE) -C xdebug TOOLCHAIN_ID="$(TOOLCHAIN_ID)" OUT_DIR="$(DIST_TOOLCHAIN_DIR)"

dist-xcov:
	@if [ "$(SKIP_UCAPI_ABI_CHECK)" != "1" ] && [ -n "$${VCS_HOME:-}" ] && [ -f "$${VCS_HOME}/linux64/include/covdb_user.h" ]; then \
		$(MAKE) -C xcov ucapi-abi-check VCS_HOME="$${VCS_HOME}"; \
	fi
	$(MAKE) -C xcov TOOLCHAIN_ID="$(TOOLCHAIN_ID)" OUT_DIR="$(DIST_TOOLCHAIN_DIR)"

dist: dist-xdebug dist-xcov
	@mkdir -p "$(DIST_TOOLCHAIN_DIR)"
	DIST_TOOLCHAIN_DIR="$(DIST_TOOLCHAIN_DIR)" TOOLCHAIN_ID="$(TOOLCHAIN_ID)" $(PYTHON) -c 'import datetime, hashlib, json, os, pathlib, subprocess; \
		out = pathlib.Path(os.environ["DIST_TOOLCHAIN_DIR"]); \
		rev = subprocess.run(["git", "rev-parse", "--short=12", "HEAD"], capture_output=True, text=True).stdout.strip() or "unknown"; \
		dirty = bool(subprocess.run(["git", "status", "--porcelain"], capture_output=True, text=True).stdout.strip()); \
		schema_path = pathlib.Path("xdebug/specs/actions/actions.yaml"); \
		schema_rev = hashlib.sha256(schema_path.read_bytes()).hexdigest() if schema_path.is_file() else "unknown"; \
		tc_id = os.environ["TOOLCHAIN_ID"]; \
		manifest = { \
			"schema_version": "xverif-toolchain-build.v1", \
			"toolchain_id": tc_id, \
			"vcs_version": os.environ.get("TOOLCHAIN_VCS_VERSION") or tc_id, \
			"verdi_version": os.environ.get("TOOLCHAIN_VERDI_VERSION") or tc_id, \
			"git_revision": rev, \
			"git_dirty": dirty, \
			"schema_revision": schema_rev, \
			"built_at_utc": datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"), \
			"targets": ["xdebug", "xcov"], \
			"verdi_home_set": bool(os.environ.get("VERDI_HOME")), \
			"vcs_home_set": bool(os.environ.get("VCS_HOME")), \
		}; \
		(out / "build_manifest.json").write_text(json.dumps(manifest, indent=2, sort_keys=True) + "\n", encoding="utf-8")'

dist-clean-toolchain:
	rm -rf "$(DIST_TOOLCHAIN_DIR)" "xdebug/build/toolchains/$(TOOLCHAIN_ID)" "xcov/build/toolchains/$(TOOLCHAIN_ID)"

dist-clean:
	rm -rf "$(XVERIF_DIST_DIR)" xdebug/build/toolchains xcov/build/toolchains

install-xverif-skill:
	$(MAKE) _install-agent-skill SKILL_SRC=skills/xverif SKILL_NAME=xverif

install-xverif-admin-skill:
	$(MAKE) _install-agent-skill SKILL_SRC=skills/xverif-admin SKILL_NAME=xverif-admin

install-xwiki-skill:
	$(MAKE) _install-agent-skill SKILL_SRC=skills/xwiki SKILL_NAME=xwiki

install-x-npi-skill:
	$(MAKE) _install-agent-skill SKILL_SRC=skills/x-npi SKILL_NAME=x-npi

install-xsimdebug-skill:
	$(MAKE) _install-agent-skill SKILL_SRC=skills/xsimdebug SKILL_NAME=xsimdebug

remove-legacy-xverif-skills:
	@set -eu; \
	for home in "$$HOME/.codex" "$$HOME/.claude" "$$HOME/.gemini/config"; do \
		for legacy in xverif-cli xverif-mcp; do \
			dst="$$home/skills/$$legacy"; \
			if [ -e "$$dst" ]; then \
				echo "==> Removing retired skill $$dst"; \
				rm -rf "$$dst"; \
			fi; \
		done; \
	done

install-all-skill: remove-legacy-xverif-skills
	@set -eu; \
	found=0; \
	for skill_md in skills/*/SKILL.md; do \
		if [ ! -e "$$skill_md" ]; then \
			continue; \
		fi; \
		found=1; \
		src=$$(dirname "$$skill_md"); \
		name=$$(basename "$$src"); \
		$(MAKE) _install-agent-skill SKILL_SRC="$$src" SKILL_NAME="$$name"; \
	done; \
	if [ "$$found" -eq 0 ]; then \
		echo "ERROR: no skills/*/SKILL.md found"; \
		exit 1; \
	fi

_install-agent-skill:
	@set -eu; \
	src="$(SKILL_SRC)"; \
	name="$(SKILL_NAME)"; \
	ts=$$(date +%Y%m%d-%H%M%S); \
	if [ ! -f "$$src/SKILL.md" ]; then \
		echo "ERROR: missing $$src/SKILL.md"; \
		exit 1; \
	fi; \
	for home in "$$HOME/.codex" "$$HOME/.claude" "$$HOME/.gemini/config"; do \
		skills_dir="$$home/skills"; \
		dst="$$skills_dir/$$name"; \
		bak="$$home/$$name-skill.bak.$$ts"; \
		echo "==> Installing $$name skill into $$dst"; \
		mkdir -p "$$skills_dir"; \
		if [ -e "$$dst" ]; then \
			echo "    existing skill found: $$dst"; \
			echo "    moving existing skill to backup outside skills dir: $$bak"; \
			mv "$$dst" "$$bak"; \
		else \
			echo "    no existing $$name skill found in $$skills_dir"; \
		fi; \
		echo "    syncing $$src -> $$dst"; \
		rsync -a --no-owner --no-group --chmod=Dg-s --delete --exclude '__pycache__/' --exclude '*.py[cod]' --exclude '.pytest_cache/' "$$src/" "$$dst/"; \
		printf 'source=%s\ncommit=%s\n' "$$src" "$$(git rev-parse --short HEAD 2>/dev/null || echo unknown)" > "$$dst/.xverif-skill-manifest"; \
		diff -qr --exclude '__pycache__' --exclude '*.pyc' --exclude '.pytest_cache' --exclude '.xverif-skill-manifest' "$$src" "$$dst"; \
		echo "    installed and verified $$name skill at $$dst"; \
	done; \
	echo "Done. Backups, if any, were moved to ~/.codex/, ~/.claude/, or ~/.gemini/config/ so agents do not load old and new skills twice."

clean:
	$(MAKE) -C xdebug clean
	$(MAKE) -C xbit clean
	$(MAKE) -C xentry clean
	$(MAKE) -C xloc clean
	$(MAKE) -C xsva clean
	$(MAKE) -C xcov clean
	$(MAKE) -C xwaveform clean

# Code coverage requires the repository Python environment (coverage/gcovr).
COVERAGE_PYTHON ?= $(if $(wildcard $(abspath .conda-xverif/bin/python)),$(abspath .conda-xverif/bin/python),python3)

coverage-fast:
	$(COVERAGE_PYTHON) tools/code_coverage/run_code_coverage.py --profile fast $(COVERAGE_ARGS)

coverage-full:
	$(COVERAGE_PYTHON) tools/code_coverage/run_code_coverage.py --profile full $(COVERAGE_ARGS)

coverage-check:
	$(COVERAGE_PYTHON) tools/code_coverage/check_thresholds.py
