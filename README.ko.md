# a6700 Pilot Video Modes

[English](README.md) · [v0.1.0-beta.1 다운로드](https://github.com/hillofsky/a6700-pilot-video-modes/releases/tag/v0.1.0-beta.1)

**Pilot이 설치된 Sony α6700(ILCE-6700), 펌웨어 2.00**용 SD 카드 모듈입니다. 카메라 메뉴에서 녹화 모드를 고르고, 원하는 메모리 호출(MR) 슬롯에서 4K·5.76K 오픈게이트를 사용할 수 있습니다. 기본 패키지는 `pilot_video_modes.so`를 교체합니다. 마이 메뉴 3페이지에서 바로 열고 싶다면 선택형 MenuUI 패키지도 설치하세요.

## 호환 환경과 녹화 모드

Pilot 커밋 `a213e27`의 ABI 2 헤더로 빌드했습니다. 원본 모듈이 명시한 의존 버전은 Pilot v0.2.0과 MenuUI v0.2.0입니다. 아래 실기 확인은 NTSC로 설정한 α6700 펌웨어 2.00 기준입니다. 순정 MenuUI와의 인터페이스는 소스로 확인했고, 최신 복구 빌드와 순정 MenuUI 조합의 실녹화는 아직 검증 전입니다. [원본 Video Modes 문서](https://github.com/Himpq/Pilot/tree/a213e273a9d7b7b21e8b8c55468146e93687e85d/modules/video_modes)

| Video Mode | 출력 | 이 빌드의 NTSC 프레임 | 촬영 설정 |
|---|---|---|---|
| Stock | 순정 해상도 | 순정 | 카메라 설정 |
| 2K OpenGate | 1920 × 1280, 3:2 | 30p, 60p | XAVC S HD, 50M, 4:2:2 10비트 |
| 6K 420 | 5760 × 3240, 16:9 | 24p | XAVC HS 4K, 4:2:0 10비트 |
| 1080p (6K OS) | 5952 × 3348 판독 후 1920 × 1080으로 축소 | 60p | XAVC S HD, 50M, 4:2:2 10비트 |
| 4K OpenGate | 3840 × 2560, 3:2 | 24p | XAVC HS 4K |
| 5.76K OpenGate | 5760 × 3840, 3:2 | 24p | XAVC HS 4K |

**PAL**에서는 코드상 두 HD 모드가 25p·50p, 6K 420이 50p를 허용합니다. 이 빌드의 4K·5.76K 오픈게이트는 NTSC 24p를 요구합니다. PAL은 실녹화 검증 전입니다. 표는 선택 가능한 모드와 목표 출력을 나타냅니다. 2K 오픈게이트 30p는 실제 녹화 파일에서 1920 × 1280, 29.97fps, 4:2:2 10비트를 확인했습니다.

## 설치 또는 업데이트

1. Releases에서 **video-modes** ZIP을 내려받습니다. 전원을 끈 카메라에서 SD 카드를 꺼내 리더기에 연결합니다. 카드에 기존 `/pilot/modules.json`, `/pilot/pilot_video_modes.so`, `/pilot/modules/pilot_video_modes/`가 있으면 PC에 백업합니다.
2. ZIP의 `pilot_video_modes.so`를 같은 이름으로 카드의 `/pilot/`에 복사합니다. 기존 Video Modes를 사용 중이면 해당 파일을 교체합니다.
3. `/pilot/modules.json`에서 `pilot_menu_ui.so`를 `pilot_video_modes.so`보다 **먼저** 로드하도록 합니다. 아래는 두 모듈만 쓰는 예시입니다. 이미 사용 중인 다른 모듈 항목은 유지하세요. 기능이 겹치는 구형 `pilot_6k.so`, `pilot_hs6k30_6k_ddrcd_ippp.so`, `pilot_cp_6k_og.so`는 목록에서 제외합니다.
4. 카드를 안전하게 꺼내 전원이 꺼진 카메라에 넣고 완전히 전원을 차단했다가 다시 켭니다. **설정 → 조작 사용자 정의 → Pilot → pilot_video_modes.so → Video Mode**를 엽니다. 설정 파일이 없으면 **Stock**으로 시작하고, 업데이트하면 기존 모드를 불러옵니다. 업데이트 직후 Stock으로 시작하려면 첫 부팅 전에 아래 복구 절차대로 `mode=0`을 지정하세요.

```json
{
  "modules": [
    "pilot_menu_ui.so",
    "pilot_video_modes.so"
  ]
}
```

## 사용 방법

- **Open Gate Slots**는 **4K·5.76K 오픈게이트**에 적용됩니다. MR 1·2·3 중 하나, 임의의 두 개 또는 셋 모두를 선택할 수 있습니다. 지정 슬롯 밖에서는 Stock으로 돌아갑니다. **Manual**은 MR 위치에 관계없이 사진/동영상/S&Q 셀렉터가 Movie일 때 선택한 오픈게이트를 적용합니다.
- **슬롯 3에서 모드를 바꾸면** 모드별 파일 형식·프레임·녹화 화질을 불러옵니다. 두 HD 모드는 XAVC S HD 50M 4:2:2 10비트로 전환하고, 4K·5.76K 오픈게이트는 NTSC에서 24p로 전환합니다. 전환이 끝난 뒤 녹화를 시작하세요.
- **프리뷰와 재생.** RAW 버퍼 크기를 바꿔야 할 때는 다이얼을 Movie에 둔 상태로 카메라가 잠시 Photo를 거쳐 돌아올 수 있습니다. 3:2 프리뷰 처리와 4K 오픈게이트의 카메라 내 재생 패치를 포함합니다. MR3 오픈게이트에서 MR2 60p 프리셋으로 갈 때는 버퍼와 화면 전환을 기다리므로 뷰파인더에서 LCD보다 오래 걸릴 수 있습니다.
- **마이 메뉴 바로가기(선택 설치).** 카드의 `/pilot/pilot_menu_ui.so`를 백업한 뒤 **menu-shortcut** ZIP에 들어 있는 같은 이름의 파일로 교체하세요. **마이 메뉴 3페이지**에 소니 순정 **파일 형식(동영상)**을 등록합니다. 완전히 전원을 껐다 켠 뒤 그 페이지에서 해당 항목을 누르면 Video Mode 선택창이 바로 열립니다. 순정 MenuUI를 계속 쓸 때는 위의 Pilot 메뉴 경로로 진입하세요.

## 주요 변경과 알려진 문제

- 2K 모드에서 선택한 120p가 6K 420에 따라오거나, 60p가 오픈게이트에 남아 프레임 선택창의 커서가 멈추던 문제를 수정했습니다.
- Movie로 바로 부팅할 때 버퍼를 준비하고 전원 스위치를 껐다 켰을 때 패치를 다시 적용하는 처리를 추가했습니다. 뷰파인더에서 MR3 → MR2 전환 시 재부팅되던 문제와 전환 중 LCD·뷰파인더를 오가면 3:2 화면비가 남던 문제에 대응했습니다.
- 이전 NTSC 빌드는 **1080p (6K OS) 24p·30p**에서 화면 깨짐이나 재부팅이 발생했고, 120p에서도 리셋이 보고됐습니다. 복구 빌드는 해당 프레임을 차단하며, 이 모드에 30p가 저장돼 있어도 적용 시 60p로 복구합니다. 이전 빌드의 60p 녹화는 동작했습니다. 최신 빌드의 실녹화는 아직 검증 전입니다. 2K 오픈게이트는 정상 확인한 30p 설정을 유지하고 60p도 허용합니다.
- **시험 배포판**입니다. 문제를 제보할 때는 펌웨어 버전, NTSC/PAL, 다이얼 위치, 모드, 프레임, LCD/EVF, 부팅·프리뷰·녹화·재생 중 어느 단계였는지 적어 주세요. 로그를 공개하기 전에 개인 정보가 있는지 확인하세요.

## 복구 또는 제거

- **Stock으로 부팅하기.** 카메라를 끈 상태에서 PC로 카드의 `/pilot/modules/pilot_video_modes/config.txt`를 열고 `mode=` 줄만 `mode=0`으로 바꿉니다. `slots=`는 유지하세요. 모드별 촬영 설정은 같은 폴더의 `movie_rates.txt`에 따로 저장됩니다.
- **부팅 전에 모듈 끄기.** `/pilot/modules.json`의 `modules` 목록에서 `pilot_video_modes.so` 항목만 제거하고 JSON 문법을 확인한 뒤 완전히 전원을 껐다 켭니다. 이전 버전으로 복구하려면 백업한 모듈·설정·목록 파일을 되돌리세요. 바로가기를 설치했다면 기존 MenuUI도 복원합니다.
- **로그 확인하기.** 부팅과 모듈 로딩은 `/pilot/log.txt`, 모드 전환은 `/pilot/modules/pilot_video_modes/module.log`에 기록됩니다. 재부팅이 반복된 후 모듈이 로드되지 않으면 `/pilot/fuse.log`와 부팅 로그에서 모듈 묶음이 격리됐는지 확인하세요.

## 빌드와 라이선스

PowerShell에서 저장소 루트를 열고 **Zig 0.15.2**로 빌드합니다. 두 AArch64 모듈은 `build/`에 생성됩니다. PC 테스트는 NTSC 프레임 제한과 이전 촬영 설정 복구를 확인합니다.

```powershell
./build-windows.ps1 -Zig zig
./build-windows.ps1 -Zig zig -Module MenuShortcut
zig cc -std=c11 -Wall -Wextra -Werror tests/test-os-recovery.c -o build/test-os-recovery.exe
./build/test-os-recovery.exe
```

통합 배포물의 라이선스는 GPLv3입니다. Himpq 원본 모듈의 MIT 고지를 함께 제공합니다. 두 바이너리에 대응하는 소스는 동일한 릴리스 태그에 있습니다. [라이선스](LICENSE) · [원작자와 기반 커밋](NOTICE.md)
