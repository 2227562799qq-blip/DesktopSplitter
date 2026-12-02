using System.Runtime.InteropServices;
using MonitorInfo = DesktopSplitter.Models.MonitorInfo;
using static DesktopSplitter.Interop.NativeMethods;

namespace DesktopSplitter.Interop;

internal static class TouchDisplays
{
    private const int TouchDeviceType = 3; // POINTER_DEVICE_TYPE_TOUCH

    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
    private struct PointerDeviceInfo
    {
        public uint DisplayOrientation;
        public IntPtr Device;
        public int DeviceType;
        public IntPtr Monitor;
        public uint StartingCursorId;
        public ushort MaxActiveContacts;
        [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 520)]
        public string ProductString;
    }

    [DllImport("user32.dll", ExactSpelling = true)]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static extern bool GetPointerDevices(ref uint count, [Out] PointerDeviceInfo[]? devices);

    [DllImport("user32.dll", ExactSpelling = true)]
    private static extern IntPtr MonitorFromPoint(POINTL point, uint flags);

    // On a legacy active split Windows may already have moved an external
    // touchscreen from this physical display onto the virtual primary.
    internal static bool IsTouchDisplay(MonitorInfo physical, MonitorInfo? legacyVirtualPrimary)
    {
        uint count = 0;
        if (!GetPointerDevices(ref count, null) || count == 0) return false;
        var devices = new PointerDeviceInfo[count];
        if (!GetPointerDevices(ref count, devices)) return false;

        IntPtr panel = FindMonitor(physical);
        IntPtr previousVirtualPrimary = legacyVirtualPrimary is null
            ? IntPtr.Zero
            : FindMonitor(legacyVirtualPrimary);
        return devices.Any(device => device.DeviceType == TouchDeviceType &&
            device.Monitor != IntPtr.Zero &&
            (device.Monitor == panel || device.Monitor == previousVirtualPrimary));
    }

    private static IntPtr FindMonitor(MonitorInfo monitor) => MonitorFromPoint(new POINTL
    {
        x = monitor.PositionX + monitor.CurrentWidth / 2,
        y = monitor.PositionY + monitor.CurrentHeight / 2,
    }, 0); // MONITOR_DEFAULTTONULL
}
