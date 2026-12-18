"""Record 10 seconds of mouse telemetry to a new CSV file."""
import csv
import time
from hidremapper import MouseController
from hidremapper.telemetry import TelemetryRecord


def main():
    with MouseController() as mouse, open("telemetry.csv", "x", newline="") as f:
        writer = csv.writer(f)
        writer.writerow(TelemetryRecord._fields)
        end = time.monotonic() + 10
        while time.monotonic() < end:
            time.sleep(0.1)
            rows = mouse.getTelemetry()
            if rows.dropped:
                print(f"Missing {rows.dropped} intervals")
            writer.writerows(rows)


if __name__ == "__main__":
    main()
