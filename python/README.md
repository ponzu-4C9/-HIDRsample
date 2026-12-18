# Python ライブラリ（任意）

mouse_v2 の指令（[形式](../mouse_v2/README.md)）を Python から送るライブラリ。PowerShell だけでも操作できるので、Python が入っている PC で使いたいときだけ使う。必要なのは `pyserial`。

```powershell
python -m pip install -e python
```

```python
from hidremapper import MouseController

with MouseController() as mouse:   # 基板の COM ポートを自動で探す。MouseController('COM5') でも可
    print(mouse.ping())
    mouse.move(100, -20)           # 右 100、上 20 カウント
    mouse.lClickDown(); mouse.lClickUp()
    mouse.wheel(1)                 # 縦ホイール上
    mouse.set_velocity(2000, 0, 0.05)  # 右へ 2000 カウント/秒、50 ms
    mouse.setMouseScale(0.5)       # 実マウスの移動を半分に
    records = mouse.getTelemetry() # 1 ms ごとの入出力の記録
```

`with` の間は 0.5 秒ごとに PING を送り、抜けるとボタンを離してポートを閉じる。関数の一覧は `hidremapper/client.py`、例は `examples/`。
