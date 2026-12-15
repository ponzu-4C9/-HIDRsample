# PythonからCTRL経由でマウスを操作する

**V2** では [mouse_v2](../mouse_v2/README.md) を書き込み、Pythonを実行するPCに **J1** を接続する。実マウスなしでも操作できる。出力先は起動時にJ1で、SW3を押すとJ2に切り替わる。V1とV2を両方接続した場合はCOM番号を指定する。

## テレメトリー

V2ファーム `1.3.0-v2` 以降で使用できる。記録は基板の起動時から常時有効。COMポートは既存の操作APIと共用する。

```python
import time
from hidremapper import MouseController

with MouseController() as mouse:
    print(mouse.getDeviceTime())  # 起動からのµs
    time.sleep(0.2)
    records = mouse.getTelemetry()
    print("未取得のまま上書きされた件数", records.dropped)
    print("手動Xの合計", sum(r.raw_dx for r in records))
    for r in records:
        if r.reports:
            print(r.timestamp_us, r.physical_dx, r.correction_dx, r.output_dx)
    print(mouse.getTelemetryStatus())
```

| 値 | 意味 |
|---|---|
| `sequence`, `timestamp_us` | 起動後1から始まる区間番号と区間末尾の時刻。番号Nは [(N−1)×1000, N×1000) µs |
| `raw_dx/dy` | 物理マウスの受信量。倍率を掛ける前のカウント |
| `physical_dx/dy` | USB転送完了を確認したレポートのうち、倍率適用後の手動成分 |
| `correction_dx/dy` | 同じレポートの出力から手動成分を引いた値。`move` と速度補正の両方を含む |
| `output_dx/dy` | USB転送完了を確認したXY合計。単位はカウント。画面座標への変換はOS側で行う |
| `command_id` | 移動指令の応答の `sequence`。0は該当なし、4294967295は複数が混在 |
| `ports`, `reports` | 出力先ビット（1=J1、2=J2、3=両方）と確認したマウスレポート数 |

受信と送信は別の区間に入ることがある。補正量の計算に使うのは `physical_dx/dy`。同じ1 ms内での逆方向の移動は相殺される。静止中も1 msごとに行がある。

- `getTelemetry()` は初回は接続した区間から、以降は前回の取得成功後から、要求時点で終了済みの区間までを返す。取得中に増えた分は次回に回す。
- `getTelemetry(after_sequence=n)` はnの次から再取得する。通常の読取位置は変わらない。`records.last_sequence` を保存して再開できる。基板の再起動で番号はリセットされる。
- `getTelemetryStatus()` は保持範囲、通常読取で取得可能な件数 `available` と上書き件数 `dropped` を返す。保持は最大4,095 ms。100〜250 msごとの取得が目安。長時間の記録には [CSV保存例](examples/telemetry_csv.py) を使える。
- `getDeviceTime()` は基板が要求を処理した時刻。PCの時計と比較する場合は呼び出し前後の `time.monotonic_ns()` の中点を使い、往復時間も残す。

## V1での接続

確認済みファーム: **1.2.0〜1.2.5**。各版の検証範囲は末尾の記録を参照。ファームの版番号による接続制限は設けない。未知の版でも下記のCTRLインターフェースで通信を試み、実際の応答・操作結果で判断する。現在の `046D:C543` レシーバーを基板に接続した状態で使用する。CTRLはPCのCOMポート、HIDはマウス入力先のPCへ接続する。今回の実装は相対移動であり、画面座標へ直接移動するsetposは提供しない。

## 導入と使用例

プロジェクト直下でインストールする。この開発PCには導入済み。

```powershell
python -m pip install -e ./python
```

```python
from hidremapper import MouseController

with MouseController() as mouse:  # V1またはV2の候補が1台なら自動選択
    print(mouse.port, mouse.ping())
    mouse.move(100, -20)          # 右100・上20カウント（ピクセル指定ではない）
    mouse.rClickDown()
    mouse.rClickUp()
    mouse.wheel(1)               # 縦ホイール正方向
    mouse.wheel(0, -1)           # 横ホイール負方向
    mouse.releaseAll()
```

COM番号を指定する場合は `MouseController('COM5')` のようにする。接続によって番号は変わる。実マウスの入力も継続して転送される。

## 操作API

| 関数 | 意味・範囲 |
|---|---|
| `move(dx, dy)` | 相対移動。各軸 -32767〜32767、右・下が正 |
| `set_velocity(vx, vy, t, max_accel=100_000, wait=True)` | 期限付き補正速度を上書き設定（1.2.5以降）。速度はカウント/秒、tは秒、加速はカウント/秒² |
| `setMouseScale(factor)` | 実マウスのX/Y共通倍率を設定（1.2.4以降）。0〜32.767、0.001刻みに丸める。初期値1.0 |
| `lClickDown()` / `lClickUp()` | 左ボタンを押す / 離す |
| `rClickDown()` / `rClickUp()` | 右ボタンを押す / 離す |
| `mClickDown()` / `mClickUp()` | 中央ボタンを押す / 離す |
| `buttonDown(button)` / `buttonUp(button)` | ボタン1〜16。1=左、2=右、3=中央。4以降は機器・OSの割当による |
| `wheel(vertical, horizontal=0)` | 各軸 -127〜127。縦の正は上、横の正は右 |
| `releaseAll()` | ソフトから押しているボタンをすべて解放 |

移動量・ボタン番号・ホイール量は整数のみ。範囲外や小数を勝手に丸めず例外にする。`setMouseScale` の係数は実数で、上記範囲内に限り0.001刻みへ丸める。負数・NaN・無限大・boolは受け付けない。ボタンは状態として保持するので、ドラッグではDown→move→Upの順に呼ぶ。物理ボタンとソフトのボタンはORで合成し、一方のUpで他方の押下を消さない。

### 実マウスの感度を設定する

```python
from hidremapper import MouseController

with MouseController() as mouse:
    mouse.setMouseScale(0.5)  # 実マウスのΔX・ΔYを半分にする
# Python終了後も半分のまま。元に戻すときは再接続して設定する。
with MouseController() as mouse:
    mouse.setMouseScale(1.0)  # 元の移動量へ戻す
```

設定は基板のRAMに保持する。Pythonのclose・releaseAll・通信タイムアウト・マウスの再接続ではリセットせず、次の設定または基板の再起動まで続く。再起動時は1.0。0なら実マウスの移動だけを止め、2.0なら2倍にする。Pythonの `move()`、ボタン、縦横ホイールには係数を掛けない。

各軸の端数を独立に持ち越すため、0.5倍で入力1カウントが2回来れば合計1カウントを送る。係数を変更した時点で以前の端数はクリアする。同じ係数の再設定では端数を維持する。拡大して1レポートの範囲を超えた整数部分は、次の物理入力を消費する前に分割送信する。クリック・ホイールは分割によって二重に送らない。

`setMouseScale()` は先行するPython命令の完了を待って適用し、適用後にDONEを返す（この設定自体は移動レポートを生成しない）。`wait=False`・Ticket・`flush()`も利用可能。旧ファームはこの命令にBAD_COMMANDを返す。設定時も対象マウスとPC側HIDがreadyであることが必要。

**1.2.3の合成方式:** 送信時に待機している物理マウスの先頭レポートとPythonの先頭命令を、共通の `mouse_report_merge()` で1件にまとめる。移動X/Y・縦横ホイールは加算、16個のボタン状態はOR。片方だけならもう片方を待たずに送る。例えば物理 `(4, -1)` と `move(10, 3)` は `(14, 2)` の1レポートになる。Python API・通信形式は同じで、move・クリック・wheel・releaseAllは同じ合成／送信経路を使う。

ボタンのDown→Upを消さないよう、各入力元のキュー順序は維持し、複数の操作を無条件に潰してまとめることはしない。加算がレポートの範囲（X/Y各±32767、ホイール各±127）を超えた分はソフト入力の残量として繰り越し、次回も物理入力と合成する。物理レポートは二重送信せず、命令のDONEは残量を含む全量のUSB転送完了後に返す。送信に失敗した場合は入力を消費しない。

通常は各呼出しがUSB転送完了の返信を待つ。`setMouseScale` と `set_velocity` は設定適用の返信を待つ。`set_velocity` はt秒の終了を待たず、移動総量も保証しない。戻り値はsequence等の辞書。これは画面への描画完了ではない。

### 基板で期限付き補正速度を生成する（1.2.5）

```python
with MouseController() as mouse:
    mouse.set_velocity(2000, 0, 0.05)  # 右向き2000カウント/秒を目標に加速、更新なしなら50msで停止
    # 推論結果が出るたびに、新しい速度を送る。約22msごとの更新でも毎回ゼロから加速しない。
    mouse.set_velocity(1000, -300, 0.05, max_accel=100_000)
    mouse.set_velocity(0, 0, 0)        # 即時停止
```

| 項目 | 実装値・意味 |
|---|---|
| `vx`, `vy` | 有限の実数。右・下が正。ベクトル長の上限20,000カウント/秒。範囲外は例外 |
| `t` | 0〜0.1秒。非ゼロ速度は1µs以上。µs整数へ切り捨て、基板の反映時点から有効 |
| `max_accel` | 有限かつ0より大きく10,000,000以下。既定100,000カウント/秒² = 0.10カウント/ms² |
| 更新周期 | 1msを目標に実経過時間で計算。実際の出力はPC側USBの送信機会に従う |
| 補正レポート上限 | XYベクトル長127カウント。保留補正もこの範囲に制限し、超過分を蓄積しない |
| 長い処理停止 | 更新間隔が10msを超えたら補正を停止し、新しい指令を待つ |
| USB送信停止 | 整数の補正が送れない状態が10msを超えたら停止。微小速度の端数だけではこの判定を始めない |
| `wait=True` | 設定反映のDONEまで待つ。t秒の満了を待たない |
| `wait=False` | Ticketを返す。`ticket.wait()` / `flush()`も設定反映まで |

速度指令はmove等のFIFOに入れず、受信・検証後に即時反映する。新指令で目標速度・加速上限・期限を置き換え、通常更新では現在速度と端数を引き継ぐ。Python側も古い返信待ちによって新しい速度を順番待ちにしない。未確認の速度指令が16件になった場合は、次の非ゼロ指令を送らず明示的に例外を返す。停止指令はこの制限を受けない。UART返信領域が満杯でも基板は最新の速度・停止を適用するが、返信できなければPython側は実行結果不明のタイムアウトとなる。

各軸の基準速度は、現在速度と目標速度が同符号なら「同符号で絶対値の小さい方」、それ以外は0。`delta = target - base` のベクトル長を `max_accel * dt` 以下に制限し、`current = base + delta` とする。速度ダウンと反転軸のゼロ化は新指令の適用時に行い、そこから実経過時間に応じて加速する。移動量は更新後の現在速度×実経過秒。補正用端数は実マウス倍率用とは別に保持する。

停止指令・期限切れ・基板の長い処理停止・USB送信停止・HID切断では、目標速度・現在速度・補正用端数・未送信補正をすべてゼロにする。減速・反転・ゼロ目標の軸も古い未送信補正と端数を破棄する。既にUSBへ投入済みのレポートは取り消せない。PING/heartbeatは速度指令の期限を延長しない。

PCへの値は、倍率適用後の実マウス＋単発move＋今回の速度補正。`setMouseScale` と加速制限の対象を混同しない。物理ボタン・ホイールは従来どおり。USBレポートの各軸±32767に収まらない速度補正は切り詰め、後から再送しない（既存moveの残量処理とは別）。`move()`が受理されると速度制御を停止し、その後単発移動を行う。クリック・ホイール・倍率設定では速度制御を停止しない。

Pythonの接続時にCONNECTを送り前接続の補正を停止する。`close()` / with終了時も、保留命令の完了を待つ前に停止を送る。プロセス強制終了では送れないため、基板の期限切れ停止が働く。旧ファームのCONNECT未対応は許容し、move等は利用できる。`set_velocity`だけは未対応エラーになる。

呼出し側はサイドボタン解放・デッドゾーン・対象消失/保留・古い推論結果で停止を送る。画像の取得開始時刻を基準に残り有効時間を計算する例（`kp_velocity`の単位はカウント/秒/画像ピクセル。移動量用P_GAINを流用しない）:

```python
import time

def update_correction(mouse, error_x, error_y, captured_at, eligible, kp_velocity):
    age = max(0.0, time.monotonic() - captured_at)
    ttl = 0.050 - age  # 同じ古い画像に毎回50msを追加しない
    if not eligible or ttl < 0.000001:
        mouse.set_velocity(0, 0, 0)
        return
    mouse.set_velocity(kp_velocity * error_x, kp_velocity * error_y,
                       t=ttl, max_accel=100_000)
```

これは呼出し側の組込み例であり、別プロジェクトの推論ループ自体は変更していない。速度上限を超える出力は、呼出し側でベクトル長を保った制限を行うかゲインを調整する。

連続制御では `wait=False` と `flush()` を使う。

```python
with MouseController() as mouse:
    for _ in range(100):
        mouse.move(1, 0, wait=False)
    mouse.flush()  # ここまでの命令すべての転送完了を待つ
```

`wait=False` はTicketを返し、個別に `ticket.wait()` もできる。未回収命令が16個になると古い命令の完了を待ってから送る。命令を大量にまとめて送る機能であり、OSのスケジューラーを含めて正確な1ms周期を保証するものではない。

`ping()` は接続・ファーム版・readyを返す。ready=falseでは対象レシーバーの列挙やHID接続が未完了であり、操作命令はNOT_READYとなる。

未知のファーム表記では `version=None` とし、PONGの情報値を `firmware_info` にそのまま返す。これだけでは例外にしない。通信タイムアウトや機器から返された操作エラーは通常どおり通知する。ファーム版番号と、16バイト通信形式のプロトコル版は別のもの。

## 終了とエラー

- `with` を抜けると保留命令を待ち、ソフトのボタンを解放してCOMポートを閉じる。
- 接続中、バックグラウンドで0.5秒ごとにPINGを送る。意図した長押しは維持する。
- ファームは有効な命令が2秒届かない場合、残っている命令を中止し、ソフトのボタンを解放する。HIDが停止中なら、再開後に解放レポートを送る。
- 命令タイムアウトでは「実行されたか不明」として `CommandTimeout` を出す。移動を二重実行しないため、自動再送しない。
- 通信断後は接続を作り直す。自動再接続・過去の操作の再実行は行わない。
- 受信機がない状態での独立した仮想マウス動作、任意の他社HIDレポート形式、絶対座標移動は今回の対象外。

## CTRL通信仕様

CH340N経由のUART **460800bps、8N1、フロー制御なし**。以前の115200bpsの4倍。RXは割り込みリングバッファで受信し、HID処理と並行して解析する。ASCIIのstatus/ping/bootselも残しており、バイナリ返信と診断ログは混在する。Python側はマジックとCRCで必要な返信を抽出する。

従来命令と全返信は16バイト。速度指令だけは下記の32バイト版。複数バイト整数・float32はリトルエンディアン。

| オフセット | サイズ | 内容 |
|---|---:|---|
| 0 | 2 | A5 5A |
| 2 | 1 | プロトコル版1 |
| 3 | 1 | opcode |
| 4 | 4 | sequence、0は禁止 |
| 8 | 2 | 引数a（符号付き） |
| 10 | 2 | 引数b（符号付き） |
| 12 | 2 | 予約、0 |
| 14 | 2 | byte 2〜13のCRC-16/CCITT-FALSE、poly=0x1021、init=0xFFFF |

命令: 1=PING、2=MOVE(a=dx,b=dy)、3=DOWN(a=button)、4=UP(a=button)、5=WHEEL(a=縦,b=横)、6=RELEASE、7=SCALE(a=倍率×1000、0〜32767、b=0)、9=CONNECT（a=b=0、sequenceが速度制御session ID）。未使用引数は0。

返信のopcode: 0x80=ACCEPTED（受付）、0x81=DONE（USB転送完了、SCALE/VELOCITY/CONNECTは設定反映完了）、0x82=ERROR、0x83=PONG。sequenceは元命令と同じ。byte 8〜9はエラー番号、10〜11は保留数、12〜13はPONGの場合1.2.0で `0x1200 | ready`、1.2.1で `0x1210 | ready`、1.2.2で `0x1220 | ready`、1.2.3で `0x1230 | ready`、1.2.4で `0x1240 | ready`、1.2.5で `0x1250 | ready`。

エラー: 1=CRC、2=未対応命令/版、3=引数不正、4=未準備、5=キュー満杯、6=同一sequenceで別内容、7=通信期限切れ、8=古い速度sequenceまたは異なるsession。

速度指令（opcode=8）は以下の32バイト。返信は従来の16バイト形式でDONEのみを返し、ACCEPTEDは返さない。

| offset | size | 内容 |
|---|---:|---|
| 0 | 2 | A5 5A |
| 2 | 1 | プロトコル版2 |
| 3 | 1 | opcode=8 |
| 4 | 4 | sequence（session内で単調増加） |
| 8 | 4 | vx、IEEE754 float32、カウント/秒 |
| 12 | 4 | vy、IEEE754 float32、カウント/秒 |
| 16 | 4 | 有効時間µs、uint32、0〜100000 |
| 20 | 4 | max_accel、IEEE754 float32、カウント/秒² |
| 24 | 4 | 直前のCONNECTで確立したsession ID |
| 28 | 2 | 予約0 |
| 30 | 2 | byte 2〜29のCRC-16/CCITT-FALSE |

キャッシュ内の同一速度指令はDONEだけを再応答し、期限を延ばさない。キャッシュから外れてもsession内の最大適用sequence以下は拒否する。新接続は新session IDを使い、旧sessionの速度指令は再実行しない。同一CONNECTの再送はsessionや速度をリセットしない。Pythonは命令を自動再送しない。

直近64件の受理済み操作について、同一sequence・同一内容の再送は再実行せず、記録済み応答を返す。キャッシュ期間外を含めた恒久的なexactly-once保証ではない。

16バイト命令のUART送信時間は理論上約0.347ms。受付と完了の2返信で32バイトなので約0.694ms。USBシリアルのバッファリング、USB HIDの1ms周期、物理入力との共有、OS/Pythonの処理時間は別途加わる。

## ファームと復旧

- 作業ソース: `experiments/receiver_identity/firmware/`
- UF2: `experiments/receiver_identity/build/hid_passthrough.uf2`
- 変更前1.1.1はコミット `199b09e` にソースとUF2を保存済み。
- 最初の安定版は `recovery/mouse_1_0_0/` にそのまま保存。

書き込み時には新ファームのUART速度を指定する。現在動作中のUART速度はprobe.pyが自動判別する。

```powershell
python tools/run_probe_experiment.py experiments/receiver_identity/build/hid_passthrough.uf2 ctrl_repeat01 --seconds 15 --baud 460800
python tools/probe.py
python python/examples/mouse_demo.py
```

最後のコマンドは接続確認のみ。`--demo` を付けたときだけ移動とホイールを送る。ログ名は未使用のものを指定する。

## 1.2.5の検証記録（2026-11-12）

- C実装の29項目とPython APIの8項目、実際の送信処理のUSBモック統合テストに成功。22msごとの更新で加速継続、実dt・斜め共通加速上限、即時減速・停止、反転、期限切れ、CPU/USB停止、微小速度の端数、時計wrap、重複とsession、返信混雑時の上書き、倍率0.5との合成、停止後に古い補正を出さないことを検証。
- Releaseビルド成功（`-Wall -Wextra -Werror`）。基板 `DE64C0746727132B` / COM5へ1.2.5を書き込み。
- `python tools/test_velocity_live.py --log verification/velocity125_final_smoke.json`: 実機で設定反映のDONE（100ms指令への応答は約3.46ms）、同一指令再送で期限延長なし、Python更新なしで期限切れ停止、端数破棄、明示停止、新接続の停止を確認。対象は整数1カウント未満の微小補正。実際の大きな補正出力の周期・軌跡をPC側で計測する試験は未実施。
- 最終起動記録・UF2ハッシュ: `verification/velocity125_final_boot.txt` / `.json`。前版復旧用: `verification/hid_passthrough124_before_velocity.uf2`。診断statusの `VELOCITY` 行で目標・現在速度、未送信量（千分の1カウント）、残りµsを確認できる。

## 1.2.4の検証記録（2026-11-12）

- `python tools/test_ctrl.py`: 18項目成功。設定命令の順序・重複抑制・永続するRAM状態、0/0.5/1/拡大倍率、正負の端数、ランダム入力の総移動量保存、オーバーフローの分割を検証。
- `python -m unittest discover -s python/tests -v`: 5項目成功。倍率のエンコード・引数検証・wait=False・終了時に倍率を戻さないことなどを検証。
- `python tools/test_mouse_merge.py`: 実際の送信ブロックとUSB完了処理で、物理X/Yだけの倍率適用、Python moveとの合成、USB失敗時の端数維持、ボタン・ホイールの維持、拡大時の分割と設定順序を検証。
- Releaseビルド成功（`-Wall -Wextra -Werror`）。基板 `DE64C0746727132B` / COM5へ書き込み、1.2.4/readyを確認。0.5倍設定後にPythonを終了し2.2秒待っても `scale_milli=500` を維持。1.0倍へ戻し、移動量0の100命令のDONEを確認。最終エラー0。実マウスの変換後移動量をPC側で測定する実機試験は未実施。
- 記録: `verification/scale124_boot.txt` / `.json`、`verification/scale124_smoke.json`。前版復旧用: `verification/hid_passthrough123_before_scale.uf2`。
- 物理入力トレースは倍率適用前の値。拡大による分割時、記録する送信時刻はその物理レポートの最初の送信分を示す。

## 1.2.3の検証記録（2026-11-12）

- `python tools/test_ctrl.py`: 14項目成功。加算、全ボタン、縦横ホイール、上限超過分の保存、送信再試行、DONEのタイミング、順序、通信期限切れ・切断時の残量破棄を確認。
- `python tools/test_mouse_merge.py`: 実際のmain.cの送信ブロックと完了コールバックをUSBモックで実行。両入力を1回で送ること、両方の完了処理、物理のみ／ソフトのみ、他のReport IDの素通し、USBビジー・失敗、上限超過時の分割を確認。
- 実機用Releaseビルド成功（`-Wall -Wextra -Werror`）。基板 `DE64C0746727132B` / COM5へ書き込み、`v=1.2.3`・ready・USB接続・移動量0の100命令のDONEを確認。実マウスとPythonの同時操作をPC側で観測する試験は未実施。
- 記録: `verification/merge123_boot.txt` / `.json`、`verification/merge123_smoke.json`。前版の復旧用UF2: `verification/hid_passthrough122_before_merge.uf2`（元の書き込み記録とSHA-256一致）。
- マウストレースのdx/dyは引き続き物理入力の受信値を示す。合成後にPCへ送られた値とは区別する。

## 1.2.0当時の検証記録（2026-11-12）

- `python tools/test_ctrl.py`: 9項目成功。実際のC実装をホスト上で動かし、CRC、分割/欠損フレームからの復帰、16件キュー、順序、重複抑制、全16ボタン、物理ボタンとの合成、通信期限切れ、機器切断、レポート形式判定を確認。
- 実機用ビルド: `-Wall -Wextra -Werror` で成功。
- 専用の空ウィンドウ内で、Windows Raw Inputに移動・左/右/中央・ボタン4/5・縦横ホイール・releaseAllが届くことを確認。意図した2.2秒の長押しも維持できた。
- 1,000件の非同期命令（移動量0）を1.089秒で完了。約918件/秒。この条件での実測であり、周期保証やエンドツーエンド遅延ではない。
- 最終CTRL統計: 受付1,020 / 完了1,020、エラー0、CRC不一致0、UART受信オーバーフロー0、待機命令0、ソフトの押下ボタン0。
- 同時に物理入力3,774件を受信・転送。観測中の物理入力キューは最大4件、満杯到達2回、受信保存〜転送完了処理の最大6,918µs、平均599µs。物理入力とソフト入力は同じマウスendpointの転送機会を交互に使うため、ソフト命令を流した際の物理入力の遅延まで1.1.0の観測値と同じにはならない。

証拠: `verification/ctrl120_boot.txt`、`verification/ctrl120_live_test2.json`、`verification/ctrl120_final_status.txt`。
最初の `ctrl120_live_test.json` はWindowsがテスト窓の自動アクティブ化を許さず、操作送信前に中止した記録。ユーザーがテスト窓をアクティブにした2回目で実機確認が完了した。
