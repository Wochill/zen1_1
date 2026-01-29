import asyncio
import argparse
import csv
import struct
import threading
from collections import deque
from datetime import datetime
from queue import SimpleQueue, Empty
from typing import List, Tuple, Optional

import tkinter as tk
from bleak import BleakClient, BleakScanner

# Optional plotting; if not installed, plotting is skipped gracefully.
try:
    import matplotlib.pyplot as plt  # type: ignore
except ImportError:
    plt = None

# Optional FFT; if numpy is missing, FFT will be disabled.
try:
    import numpy as np  # type: ignore
except ImportError:
    np = None

NUS_SERVICE_UUID = "6e400001-b5a3-f393-e0a9-e50e24dcca9e"
NUS_TX_UUID = "6e400003-b5a3-f393-e0a9-e50e24dcca9e"  # Notify from device
NUS_RX_UUID = "6e400002-b5a3-f393-e0a9-e50e24dcca9e"  # Write to device (gain control)


def parse_frame(data: bytes) -> List[Tuple[int, int, int, int]]:
    if len(data) < 3:
        return []
    seq, count = struct.unpack_from("<HB", data, 0)
    if count == 0 or count > 10:
        return []  # ignore non-data (e.g., ACK text)
    expected = 3 + count * 8
    if len(data) < expected:
        return []  # malformed
    samples = []
    offset = 3
    for _ in range(count):
        ch0, ch1, ts = struct.unpack_from("<hhI", data, offset)
        samples.append((seq, ch0, ch1, ts))
        offset += 8
    return samples


async def connect_and_run(name: Optional[str], addr: Optional[str], csv_path: Optional[str],
                          enable_plot: bool, enable_fft: bool,
                          lsb_ch0_uv: float, lsb_ch1_uv: float,
                          gain_ch0: Optional[int], gain_ch1: Optional[int],
                          gain_queue: Optional[SimpleQueue]):
    # ring buffers for plotting (store in microvolts)
    buf_ch0: deque[float] = deque(maxlen=2000)
    buf_ch1: deque[float] = deque(maxlen=2000)
    buf_ts: deque[int] = deque(maxlen=2000)
    lsb = {"ch0": lsb_ch0_uv, "ch1": lsb_ch1_uv}

    do_plot = enable_plot and plt is not None
    do_fft = enable_fft and plt is not None and np is not None

    device = None
    if addr:
        print(f"Scanning for device with address {addr}...")
        device = await BleakScanner.find_device_by_address(addr, timeout=10.0)
    else:
        print(f"Scanning for device with name '{name}'...")
        device = await BleakScanner.find_device_by_name(name, timeout=10.0)
    if not device:
        print(f"\nError: Device '{name}' not found!")
        print("\nTroubleshooting:")
        print("1. Ensure the device is powered on and advertising")
        print("2. Check that Bluetooth is enabled on your computer")
        print("3. Try scanning for all devices to see available names")
        print("4. If using a different name, use: --name <actual_name>")
        print("5. Or use MAC address directly: --addr <MAC_ADDRESS>")
        raise RuntimeError(f"device '{name}' not found")

    print(f"Connecting to {device.address} ...")
    async with BleakClient(device) as client:
        print("Connected")

        if csv_path:
            csv_file = open(csv_path, "w", newline="", encoding="utf-8")
            writer = csv.writer(csv_file)
            writer.writerow(["timestamp_host", "seq", "ch0", "ch1", "ts_device"])
        else:
            writer = None
            csv_file = None

        def handle(_, payload: bytearray):
            samples = parse_frame(payload)
            now = datetime.utcnow().isoformat()
            for seq, ch0, ch1, ts_dev in samples:
                line = f"{now} seq={seq} ch0={ch0} ch1={ch1} ts={ts_dev}"
                print(line)
                if writer:
                    writer.writerow([now, seq, ch0, ch1, ts_dev])
                if do_plot:
                    buf_ch0.append(ch0 * lsb["ch0"])
                    buf_ch1.append(ch1 * lsb["ch1"])
                    buf_ts.append(ts_dev)

        await client.start_notify(NUS_TX_UUID, handle)
        print("Subscribed to NUS notifications. Press Ctrl+C to stop.")

        async def send_gain(ch0: int, ch1: int):
            if ch0 <= 0 or ch1 <= 0:
                print("Invalid gain values (must be >0)")
                return
            cmd = f"GAIN {ch0} {ch1}".encode("ascii")
            try:
                await client.write_gatt_char(NUS_RX_UUID, cmd, response=True)
                lsb["ch0"] = 585.94 / float(ch0)
                lsb["ch1"] = 585.94 / float(ch1)
                print(f"Sent gain command: {cmd.decode()} | LSB ch0={lsb['ch0']:.3f} µV, ch1={lsb['ch1']:.3f} µV")
            except Exception as e:
                print(f"Failed to send gain command: {e}")

        if gain_ch0 is not None and gain_ch1 is not None:
            await send_gain(gain_ch0, gain_ch1)

        async def process_gain_queue():
            while True:
                try:
                    ch0, ch1 = gain_queue.get_nowait() if gain_queue else (None, None)
                except Empty:
                    pass
                else:
                    if ch0 is not None and ch1 is not None:
                        await send_gain(ch0, ch1)
                await asyncio.sleep(0.1)

        plot_task = None
        gain_task = None
        fft_task = None
        if gain_queue is not None:
            gain_task = asyncio.create_task(process_gain_queue())
        if do_plot:
            plt.ion()
            fig, ax = plt.subplots(2, 1, sharex=True)
            ln0, = ax[0].plot([], [], label="CH0 (µV)")
            ln1, = ax[1].plot([], [], label="CH1 (µV)", color="orange")
            ax[0].legend()
            ax[1].legend()
            ax[0].set_ylabel("CH0 (µV)")
            ax[1].set_ylabel("CH1 (µV)")
            ax[1].set_xlabel("Sample index (n)")

            async def update_plot():
                while True:
                    if buf_ts:
                        x = range(len(buf_ts))
                        ln0.set_data(x, list(buf_ch0))
                        ln1.set_data(x, list(buf_ch1))
                        ax[0].relim(); ax[0].autoscale_view()
                        ax[1].relim(); ax[1].autoscale_view()
                        fig.canvas.draw_idle()
                        fig.canvas.flush_events()
                    await asyncio.sleep(0.05)

            plot_task = asyncio.create_task(update_plot())

        if do_fft:
            fig_fft, ax_fft = plt.subplots(1, 1)
            ln_fft, = ax_fft.plot([], [], label="CH0 FFT")
            ax_fft.set_xlabel("Frequency (Hz)")
            ax_fft.set_ylabel("Amplitude")
            ax_fft.legend()

            async def update_fft():
                sample_rate = 500.0  # Hz, must match firmware
                min_len = 256
                while True:
                    if len(buf_ch0) >= min_len:
                        data = np.array(buf_ch0, dtype=np.float32)
                        window = np.hanning(len(data))
                        spec = np.fft.rfft(data * window)
                        freq = np.fft.rfftfreq(len(data), d=1.0 / sample_rate)
                        amp = np.abs(spec)
                        ln_fft.set_data(freq, amp)
                        ax_fft.set_xlim(0, sample_rate / 2)
                        ax_fft.relim(); ax_fft.autoscale_view()
                        fig_fft.canvas.draw_idle()
                        fig_fft.canvas.flush_events()
                    await asyncio.sleep(0.1)

            fft_task = asyncio.create_task(update_fft())

        try:
            while True:
                await asyncio.sleep(1)
        except KeyboardInterrupt:
            print("Stopping...")
        finally:
            await client.stop_notify(NUS_TX_UUID)
            if gain_task:
                gain_task.cancel()
            if fft_task:
                fft_task.cancel()
            if plot_task:
                plot_task.cancel()
            if writer:
                csv_file.close()


def main():
    parser = argparse.ArgumentParser(description="host_demo NUS client")
    parser.add_argument("--name", default="neuralzentest", help="device name to find")
    parser.add_argument("--addr", help="device MAC/UUID address (skip name scan)")
    parser.add_argument("--csv", help="optional CSV output path")
    parser.add_argument("--no-plot", action="store_true", help="disable live plot")
    parser.add_argument("--no-fft", action="store_true", help="disable FFT spectrum plot")
    parser.add_argument("--lsb-ch0-uv", type=float,
                        help="LSB to microvolt for CH0 (default assumes KS1092 gain 540)")
    parser.add_argument("--lsb-ch1-uv", type=float,
                        help="LSB to microvolt for CH1 (default assumes KS1092 gain 1020)")
    parser.add_argument("--gain-ch0", type=int, help="Set KS1092 gain for channel 1 (e.g. 540)")
    parser.add_argument("--gain-ch1", type=int, help="Set KS1092 gain for channel 2 (e.g. 1020)")
    parser.add_argument("--gui", action="store_true", help="Open a simple tkinter GUI to set gain")
    args = parser.parse_args()

    # Default LSB based on SAADC: Vref 0.6V, gain 1/4 => FS 2.4V; 12-bit LSB=585.94 µV
    # CH0 default gain 540 => ~1.085 µV/LSB; CH1 default gain 1020 => ~0.574 µV/LSB
    lsb0 = args.lsb_ch0_uv if args.lsb_ch0_uv is not None else (585.94 / 540.0)
    lsb1 = args.lsb_ch1_uv if args.lsb_ch1_uv is not None else (585.94 / 1020.0)

    gain_queue: Optional[SimpleQueue] = None
    if args.gui:
        gain_queue = SimpleQueue()

        def gui_thread():
            root = tk.Tk()
            root.title("KS1092 Gain Control")
            tk.Label(root, text="CH1 Gain:").grid(row=0, column=0)
            tk.Label(root, text="CH2 Gain:").grid(row=1, column=0)
            e1 = tk.Entry(root)
            e2 = tk.Entry(root)
            e1.grid(row=0, column=1)
            e2.grid(row=1, column=1)
            if args.gain_ch0:
                e1.insert(0, str(args.gain_ch0))
            if args.gain_ch1:
                e2.insert(0, str(args.gain_ch1))

            def apply():
                try:
                    g0 = int(e1.get())
                    g1 = int(e2.get())
                    gain_queue.put((g0, g1))
                except ValueError:
                    pass

            tk.Button(root, text="Apply", command=apply).grid(row=2, column=0, columnspan=2, pady=5)
            root.mainloop()

        threading.Thread(target=gui_thread, daemon=True).start()

    asyncio.run(connect_and_run(args.name, args.addr, args.csv, not args.no_plot,
                                not args.no_fft, lsb0, lsb1, args.gain_ch0, args.gain_ch1, gain_queue))


if __name__ == "__main__":
    main()

