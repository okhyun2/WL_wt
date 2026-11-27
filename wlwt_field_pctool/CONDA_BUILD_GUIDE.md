# Anaconda 빌드 환경 구축 안내

WL_wt 현장 유지보수 도구를 **Anaconda 가상환경에서 빌드**하기 위한 절차서입니다.
Python 을 시스템에 직접 설치할 필요가 없고, 다른 프로젝트의 패키지와 충돌하지 않습니다.

---

## 1. 이 문서로 만들어지는 것

| 파일 | 역할 |
|---|---|
`environment.yml` | conda 환경 정의서 (`wlwt_field`) |
`setup_env.bat` | 환경 생성/갱신 — **최초 1회** |
`build_exe.bat` | exe 빌드 — **배포할 때마다** |
`run_app.bat` | 소스에서 바로 실행 (개발·확인용) |
`dist\WLWT_FieldTool.exe` | 최종 산출물 (단일 실행 파일) |

---

## 2. 준비물

**Anaconda (또는 Miniconda) 설치** — https://www.anaconda.com/download

설치 시 체크 옵션:

- **"Add Anaconda to my PATH"** 는 체크하지 않아도 됩니다.
  `setup_env.bat` 이 표준 설치 경로를 직접 탐색하기 때문입니다.
- 설치 경로를 `D:\tools\anaconda3` 처럼 비표준으로 바꿨다면 9장 문제 해결을 참조하십시오.

> Python 은 따로 설치하지 마십시오. conda 환경 안의 Python 3.11 을 사용합니다.

---

## 3. 실행 순서 (3단계)

### 1단계 — 환경 생성 (최초 1회, 3~5분)

`setup_env.bat` 더블클릭.

```
[1/4] conda found : C:\Users\<user>\anaconda3\condabin\conda.bat
      conda 26.x.x
[2/4] checking environment "wlwt_field" ...
      not found  -> creating from environment.yml
[3/4] activating "wlwt_field" ...
[4/4] verifying packages ...
  python   : 3.11.18
  tkinter  : 8.6
  pyserial : 3.5
  pyinst   : 6.22.3
   DONE. Environment "wlwt_field" is ready.
```

`python : 3.11.x` 와 `pyinst : 6.x` 가 찍히면 성공입니다.
두 번째 실행부터는 `exists -> updating` 으로 바뀌며 빠르게 끝납니다.

### 2단계 — 빌드 (배포할 때마다, 1~2분)

`build_exe.bat` 더블클릭.

```
[1/5] checking environment "wlwt_field" ...
[2/5] checking packages ...
[3/5] cleaning previous output ...
[4/5] building WLWT_FieldTool.exe ...
[5/5] verifying output ...
      file : ...\dist\WLWT_FieldTool.exe  (약 12~20 MB)
      smoke test - launching for 4 seconds ...
      OK  : window process is running
  BUILD OK
```

`BUILD OK` 가 나오면 `dist\WLWT_FieldTool.exe` 를 배포하십시오.
`dist\` 안에는 `README.md`(현장 배포용 안내)도 함께 복사됩니다.

### 3단계 (선택) — 소스 실행

`run_app.bat` — exe 를 만들지 않고 바로 띄웁니다. 화면 수정 후 빠르게 확인할 때 사용하십시오.

---

## 4. 수동 명령 (Anaconda Prompt)

스크립트 없이 직접 하려면 **Anaconda Prompt** 를 열고 프로젝트 폴더로 이동합니다.

```
conda env create -f environment.yml
conda activate wlwt_field
python wlwt_field_tool.py                  :: 소스 실행
pyinstaller --onefile --noconsole --name WLWT_FieldTool wlwt_field_tool.py
```

이미 있는 환경을 정의서 기준으로 다시 맞추려면:

```
conda env update -f environment.yml --prune
```

---

## 5. 환경 구성 내용

| 패키지 | 버전 | 용도 |
|---|---|---|
`python` | 3.11 | 런타임 (PyInstaller 6.x 와 궁합이 가장 안정적) |
`tk` | 8.6 | GUI (tkinter) |
`pyserial` | 3.5 | USB-시리얼 통신 |
`pyinstaller` | 6.x | 단일 실행 파일 패키징 |
`pip` | 최신 | 패키지 폴백 |

채널은 `conda-forge` 를 우선 사용합니다. Anaconda 기본 채널보다 바이너리 최신성이 좋고,
`pyinstaller` / `pyserial` 이 모두 conda 패키지로 제공되어 pip 컴파일 문제를 피할 수 있습니다.

---

## 6. 스크립트가 자동으로 처리하는 것

| 동작 | 설명 |
|---|---|
conda 경로 탐색 | `%USERPROFILE%\anaconda3`, `miniconda3`, `%ProgramData%`, `C:\Anaconda3` 등 11곳 + PATH 역추적 |
환경 없으면 생성 | `environment.yml` 로 자동 생성 |
환경 있으면 갱신 | `--prune` 으로 정의서와 일치시킴 |
패키지 검증 | `tkinter`/`serial`/`PyInstaller` import 실패 시 pip 로 자동 보완 |
클린 빌드 | `build\`, `dist\`, `*.spec` 삭제 후 빌드 (이전 산출물 혼입 방지) |
용량 절감 | numpy·pandas·matplotlib·PyQt 등 미사용 대형 모듈 `--exclude-module` |
산출물 확인 | exe 존재 여부 + 파일 크기 출력 |
스모크 테스트 | exe 를 4초 실행해 프로세스 생존 확인 후 종료 |
한글 처리 | `chcp 65001` 적용 (스크립트 본문 자체는 영문이라 깨짐 없음) |

---

## 7. 이 구성의 검증 결과

본 문서 작성 시점에 **동일한 `environment.yml` 로 환경을 실제 생성하여 확인한 결과**입니다.

| 항목 | 결과 |
|---|---|
`conda env create -f environment.yml` | 성공 (`rc=0`, 해석·설치 완료) |
`import tkinter, serial, PyInstaller` | 성공 |
실제 버전 | python `3.11.18` / tkinter `8.6` / pyserial `3.5` / pyinstaller `6.22.3` |
GUI 기동 | 성공 — 창 생성 및 타이틀 확인 |
`pyinstaller --onefile --windowed` 패키징 | 성공 (`rc=0`, 단일 파일 생성) |
패키징 산출물 실행 | 성공 — 5초간 정상 구동 유지 |

> **주의**: 위 패키징 검증은 리눅스 환경에서 수행한 것입니다.
> **Windows 용 `.exe` 는 Windows PC 에서만 만들어집니다.** 리눅스/맥에서 빌드한 파일은
> 해당 OS 용 실행 파일이므로 Windows 로 가져가면 실행되지 않습니다.
> 반드시 2장의 Windows PC 에서 `build_exe.bat` 을 실행하십시오.

---

## 8. 빌드 산출물 배포 시 주의

- **단일 파일(exe) 하나만 배포**하면 됩니다. Python 설치 불필요.
- 실행 시 3~5초 늦게 창이 뜨는 것은 정상입니다 (onefile 은 임시 폴더에 압축을 풉니다).
- **코드 서명이 없어** Windows SmartScreen 경고가 뜰 수 있습니다 → "추가 정보 → 실행".
- 일부 백신이 PyInstaller 산출물을 오탐할 수 있습니다 → 현장 PC 예외 등록을 권장합니다.
- 펌웨어 업데이트 기능은 **STM32CubeProgrammer 설치가 별도로 필요**합니다.
  앱이 6단계 진입 시 설치 여부를 자동 확인해 안내합니다.

---

## 9. 문제 해결

| 증상 | 원인 / 조치 |
|---|---|
`Anaconda / Miniconda was not found` | 비표준 경로 설치. `setup_env.bat` 상단에 `set "CONDA_BAT=D:\...\condabin\conda.bat"` 한 줄 추가 |
`conda : command not found` (Anaconda Prompt) | Anaconda 재설치 또는 `conda init cmd.exe` 실행 후 창 재시작 |
`PackagesNotFoundError: python=3.11` | 사내망/미러 환경. `channels` 에 사내 미러 추가 후 `conda clean -i` |
`Solving environment` 이 매우 느림 | conda 23.10+ 는 libmamba 기본. 구버전이면 `conda install -n base conda-libmamba-solver` |
`SSLError` / `ProxyError` | 사내 프록시. `set HTTPS_PROXY=http://proxy:8080` 후 재실행 |
`ModuleNotFoundError: _tkinter` | `conda install -n wlwt_field tk` |
`pyinstaller: Python library not found` | conda python 과 pip pyinstaller 혼용. `conda remove -n wlwt_field pyinstaller` 후 `pip install pyinstaller` |
exe 실행 즉시 종료 | `--noconsole` 이라 오류가 안 보임. `run_app.bat` 으로 소스 실행해 오류 확인 |
exe 가 백신에 삭제됨 | 예외 등록. 필요 시 빌드 PC 와 배포 PC 백신 정책 확인 |
`BUILD FAILED` + `Permission denied` | exe 가 실행 중. 창을 닫고 재실행 |
한글 깨짐 (구형 Windows) | 스크립트는 영문 출력이므로 무관. 앱 화면은 tkinter 가 처리 |
환경이 꼬임 | `conda env remove -n wlwt_field` 후 `setup_env.bat` 재실행 |

---

## 10. 환경 재생성 / 삭제

```
conda env remove -n wlwt_field      :: 삭제
setup_env.bat                        :: 재생성
conda env list                       :: 목록 확인
```

팀에 **정확히 같은 버전**을 고정 배포하려면 (빌드 PC 에서 1회):

```
conda activate wlwt_field
conda env export > environment.lock.yml
```

이후에는 `environment.lock.yml` 로 생성하면 됩니다.

```
conda env create -f environment.lock.yml
```

---

## 11. 폴더 구성

```
wlwt_field_tool\
├─ wlwt_field_tool.py        앱 본체
├─ environment.yml           conda 환경 정의
├─ setup_env.bat             환경 생성 (최초 1회)
├─ build_exe.bat             exe 빌드
├─ run_app.bat               소스 실행
├─ requirements.txt          pip 전용 폴백
├─ README.md                 현장 배포용 사용 안내
└─ CONDA_BUILD_GUIDE.md      이 문서
```

---

## 12. 구버전 conda (4.12 이하) 대응

`conda env create` 는 **conda 4.12 에서 `-y` 옵션을 지원하지 않습니다.**
(`-y` 는 최신 conda 에서만 허용 — 4.12 에서 실행하면 `unrecognized arguments: -y` 로 실패)

이 프로젝트의 스크립트는 다음처럼 동작하므로 **버전과 무관하게 실행**됩니다.

| 단계 | 사용 명령 | 비고 |
|---|---|---|
1순위 | `conda env create -f environment.yml` | `-y` **없이** 실행. 확인 프롬프트가 없어 무인 진행됨(실측 확인) |
2순위 (자동 폴백) | `conda create -n wlwt_field -c conda-forge python=3.11 pip -y` → `pip install pyserial pyinstaller` | 1순위가 실패할 때만. `conda create` 는 4.12 에서도 `-y` 지원 |

즉 **conda 4.12.0 에서도 `setup_env.bat` 이 그대로 동작**합니다.
1순위가 오래된 solver 문제로 실패하면 2순위로 자동 전환되어 환경은 만들어집니다.

### conda 4.12 사용 시 참고

- solver 가 `classic` 이라 **해석이 5~10분 걸릴 수 있습니다.** 멈춘 것이 아니므로 기다리십시오.
- `Solving environment` 에서 오래 걸리면 conda 업그레이드를 권장합니다(선택):
  ```
  conda update -n base -c defaults conda
  ```
  업그레이드 후에는 `libmamba` solver 가 기본이 되어 훨씬 빨라집니다.
- 2순위 폴백으로 만들어진 환경도 **빌드 결과는 동일**합니다.
  python 은 conda 에서, pyserial·pyinstaller 는 pip 에서 설치될 뿐입니다.

---

## 13. 배포용 패키지 생성 (`make_release.bat`)

현장에 넘길 **배포 묶음**을 만드는 전용 스크립트입니다. `build_exe.bat` 이 exe 하나만 만들 때,
이 스크립트는 **버전·날짜가 붙은 폴더 + zip + 체크섬**까지 한 번에 만듭니다.

```
make_release.bat            빌드부터 다시 하고 패키지 생성
make_release.bat nobuild    기존 dist exe 를 그대로 패키징 (빌드 생략)
```

### 산출물

```
release\
├─ WLWT_FieldTool_v1.0.0_20261126\        배포 폴더
│   ├─ WLWT_FieldTool.exe                  실행 파일
│   ├─ README.md                           현장 사용 안내
│   ├─ RELEASE.txt                         버전·빌드일시·구성·첫 실행 안내
│   └─ SHA256SUMS.txt                      무결성 체크섬
└─ WLWT_FieldTool_v1.0.0_20261126.zip      현장 배포용 압축 파일
```

**현장에는 zip 하나만 보내면 됩니다.**

### 처리 순서 (8단계)

| 단계 | 내용 |
|---|---|
1 | conda 환경 `wlwt_field` 확인·활성화, 패키지 존재 확인 |
2 | `wlwt_field_tool.py` 에서 `APP_VERSION` 자동 추출 → 폴더명에 반영 |
3 | PyInstaller 빌드 (`nobuild` 인자 시 생략) |
4 | `release\<이름>` 폴더 준비 (같은 이름이 있으면 삭제 후 재생성) |
5 | exe · README 복사 |
6 | `RELEASE.txt` 생성 |
7 | SHA256 계산 → `SHA256SUMS.txt` (PowerShell 실패 시 `certutil` 자동 폴백) |
8 | PowerShell `Compress-Archive` 로 zip 생성, 크기 확인 |

### 특징

- **버전 자동** — 파일명에 `APP_VERSION` 이 그대로 들어갑니다. 버전을 올리면 패키지명도 따라갑니다.
- **날짜 자동** — `yyyyMMdd`. PowerShell 이 없으면 `%DATE%` 로 폴백.
- **체크섬 동봉** — 현장에서 파일이 변조·손상됐는지 확인할 수 있습니다.
  ```
  certutil -hashfile WLWT_FieldTool.exe SHA256
  ```
- **zip 실패해도 폴더는 남김** — 압축만 실패하면 폴더를 직접 압축해 보낼 수 있게 안내합니다.
- **기존 폴더 자동 정리** — 같은 버전·날짜로 다시 돌려도 이전 산출물이 섞이지 않습니다.
- **이전 버전은 삭제하지 않음** — `release\` 아래 다른 날짜 폴더는 그대로 보존됩니다.

### 배포 전 확인 체크리스트

| 확인 | 방법 |
|---|---|
버전이 맞는가 | 패키지 폴더명과 6단계 화면의 타이틀 버전 비교 |
exe 가 실행되는가 | 배포 PC 에서 zip 해제 후 더블클릭 (3~5초 지연은 정상) |
체크섬이 맞는가 | `certutil -hashfile WLWT_FieldTool.exe SHA256` 결과와 `SHA256SUMS.txt` 비교 |
백신 오탐 없는가 | 현장 PC 백신 예외 등록 (PyInstaller 산출물 특성) |
안내문 포함됐는가 | zip 안에 `README.md` 존재 확인 |
