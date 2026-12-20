# mouse_v2: PC からマウスを操作する

`firmware` に `-DMOUSE_V2=ON` を付けてビルドする（手順はリポジトリ直下の README「Building」）。出力は `mouse_v2.uf2`、版は `1.3.2-v2`。

- 操作する PC を J1（「1」の口）につなぎ、J1 の COM ポート（USB ID CAFE:4D11）に下の形式の指令を送る。DTR を有効にして開く。速度の設定値は何でもよい。
- 指令の出力先は起動時は J1。キーボードスイッチ（SW3）で J2 に切り替わる。切り替えると未完了の指令を取り消し、元の出力先でボタンを離す。
- 実マウスの入力はそのまま送られ、指令と合成される（移動・ホイールは加算、ボタンは OR）。実マウスがなくても操作できる。
- PC からは普通のマウス（ブートマウス: ボタン 5 個、移動とホイールは 1 回 ±127）に見える。大きな MOVE は 1 ms ごとのレポートに分けて送る（1000 カウントなら約 8 ms）。
- 有効な指令が 2 秒届かないと、残りの指令を取り消してボタンを離す。押したままにするときは 0.5 秒ごとに PING を送る。
- 入力側（3・4 の口）のハブが応答しなくなると、ファームがハブをリセットしてつなぎ直す。キーボードとマウスは 2〜5 秒で戻り、その間キーとボタンは離した状態になる。回数は `status` の `hub_resets` に出る。
- テキストの `status`（1 回出力）、`status on` / `status off`（毎秒出力）、`bootsel`、`hubreset`（ハブのリセットを手動で行う）も同じポートで受け付ける。返信とログは混ざって届くので、返信はマジックと CRC で探す。

## 指令の形式（16 バイト、リトルエンディアン）

| バイト | 内容 |
|---|---|
| 0–1 | `A5 5A` |
| 2 | 1（形式の版） |
| 3 | 命令 |
| 4–7 | sequence（0 以外。指令ごとに変える） |
| 8–9 | 引数 a（int16） |
| 10–11 | 引数 b（int16） |
| 12–13 | 0 |
| 14–15 | バイト 2–13 の CRC-16/CCITT-FALSE（poly 0x1021、初期値 0xFFFF） |

| 命令 | 意味 |
|---|---|
| 1 PING | 返信 PONG。12–13 バイトは `0x1250 \| ready` |
| 2 MOVE | 相対移動 a=dx、b=dy（各 ±32767、右・下が正。単位はカウントでピクセルではない） |
| 3 DOWN / 4 UP | ボタン a を押す / 離す（1 左、2 右、3 中央、4・5 戻る・進む。6〜16 も受け付けるが PC には届かない） |
| 5 WHEEL | a=縦（正が上）、b=横（正が右）、各 ±127 |
| 6 RELEASE | 指令で押したボタンをすべて離す |
| 7 SCALE | 実マウスの移動の倍率 a/1000（0–32767）。基板の再起動まで続く |
| 9 CONNECT | 速度指令の session を始める。sequence が session ID |

返信も 16 バイトで同じ並び。命令の位置に 0x80 ACCEPTED（受付）、0x81 DONE（USB 送信完了。SCALE と CONNECT は反映完了）、0x82 ERROR、0x83 PONG が入り、sequence は元の指令と同じ。ERROR ではバイト 8–9 が理由: 1 CRC、2 未対応の命令、3 引数、4 未準備、5 待ち行列が満杯（16 件）、6 同じ sequence で内容が違う、7 通信の期限切れ、8 古い速度指令。

速度指令（命令 8）は 32 バイト: `A5 5A`、2（形式の版）、8、sequence、vx・vy（float32、カウント/秒、ベクトル長 20000 まで）、有効時間（uint32 µs、100000 まで）、max_accel（float32、カウント/秒²）、CONNECT の session ID、0（2 バイト）、バイト 2–29 の CRC。返信は DONE のみ。基板が 1 ms ごとに加速を制限しながら動かし、有効時間が過ぎると止まる。新しい指令で目標を置き換える。MOVE を受けると止まる。

命令 10（基板の時刻）と 11（1 ms ごとの入出力の記録、最大 4095 ms 分）の形式は `python/hidremapper/telemetry.py` にある。

## PowerShell の例

インストール不要。2026-12-18 に基板で PING と MOVE(0,0) の返信を確認した。

```powershell
$dev  = Get-CimInstance Win32_PnPEntity | Where-Object { $_.PNPDeviceID -like 'USB\VID_CAFE&PID_4D11*' -and $_.Name -match '\(COM\d+\)' } | Select-Object -First 1
$port = New-Object System.IO.Ports.SerialPort ([regex]::Match($dev.Name, 'COM\d+').Value), 460800
$port.DtrEnable = $true; $port.ReadTimeout = 1000; $port.Open()
$script:seq = [uint32](Get-Random -Minimum 1 -Maximum 1000000)

function Get-Crc16([byte[]]$b, [int]$from, [int]$count) {
  $crc = 0xFFFF
  for ($i = $from; $i -lt $from + $count; $i++) {
    $crc = $crc -bxor ([int]$b[$i] -shl 8)   # [int] is needed: a byte shifted left by 8 becomes 0
    for ($k = 0; $k -lt 8; $k++) { if ($crc -band 0x8000) { $crc = (($crc -shl 1) -bxor 0x1021) -band 0xFFFF } else { $crc = ($crc -shl 1) -band 0xFFFF } }
  }
  $crc
}
function Send-Mouse([byte]$op, [int16]$a = 0, [int16]$b = 0) {
  $script:seq = [uint32]($script:seq + 1)
  $f = New-Object byte[] 16
  $f[0] = 0xA5; $f[1] = 0x5A; $f[2] = 1; $f[3] = $op
  [BitConverter]::GetBytes($script:seq).CopyTo($f, 4)
  [BitConverter]::GetBytes($a).CopyTo($f, 8)
  [BitConverter]::GetBytes($b).CopyTo($f, 10)
  [BitConverter]::GetBytes([uint16](Get-Crc16 $f 2 12)).CopyTo($f, 14)
  $port.Write($f, 0, 16)
  $buf = New-Object System.Collections.Generic.List[byte]
  $end = [DateTime]::Now.AddSeconds(2)
  while ([DateTime]::Now -lt $end) {
    while ($port.BytesToRead) { $buf.Add([byte]$port.ReadByte()) }
    for ($i = 0; $i + 16 -le $buf.Count; $i++) {
      if ($buf[$i] -ne 0xA5 -or $buf[$i + 1] -ne 0x5A) { continue }
      $r = $buf.GetRange($i, 16).ToArray()
      if ([BitConverter]::ToUInt16($r, 14) -ne (Get-Crc16 $r 2 12)) { continue }
      if ([BitConverter]::ToUInt32($r, 4) -ne $script:seq -or $r[3] -lt 0x81) { continue }
      return [pscustomobject]@{ reply = ('{0:X2}' -f $r[3]); a = [BitConverter]::ToInt16($r, 8); info = ('{0:X4}' -f [BitConverter]::ToUInt16($r, 12)) }
    }
    Start-Sleep -Milliseconds 1
  }
  throw "no reply to command $op"
}

Send-Mouse 1          # PING -> reply 83
Send-Mouse 2 100 -20  # 右へ 100、上へ 20 -> reply 81
$port.Close()
```

## ビルド時の指定（省略できる）

| 指定 | 既定 | 内容 |
|---|---|---|
| `-DV2_RAM_LOOPS=OFF` | ON | 2 つのコアのメインループをフラッシュから実行する（RAM の空きが足りないとき） |
| `-DV2_PROFILE=ON` | OFF | シリアルの `prof` コマンドで、区間ごとの CPU サイクル数を出す |

## 測った結果（V2 基板 1 枚、開発者の PC 1 台、2026-12-13）

- PING の往復は中央値 997 µs。PC 側の USB の刻み（約 500 µs）で決まっている。
- J1・J2 のカーソル往復、速度指令、出力先の切り替えを確認した。
- 2026-12-18、普通のマウスとして名乗る形に変えた後: MOVE 300 が J1・J2 とも 127 + 127 + 46 のレポートに分かれて届いた。MOVE 400 と速度指令を重ねても、速度指令の分（290 カウント）は欠けずに届いた（合計 690）。実マウスと速度指令を同時に動かした場合と、他の PC では測っていない。
