# FileCommander appearance

Open **Settings → View → Appearance**. Changes appear immediately. Click **OK** to save them, or use **Cancel** or **Esc** in **Settings** to restore the appearance you had when you opened the dialog. If the color picker is open, the first **Esc** cancels only the color choice.

## General settings and accent

On **General**, choose **Theme**, **Font**, **Font size** and **Interface zoom**.

Under **Accent color**, click **Choose...** to change the selection background. FileCommander automatically picks contrasting selected text and uses the accent for links when contrast is sufficient. **Default** restores the theme accent. Explicit color overrides take precedence.

## Fonts and colors by region

On **Fonts and colors**, choose a **Region**. **Entire application** sets shared values. Individual regions inherit them until you set their own values.

For example, to change only the background of marked files, choose **File panels**, search for **Marked file background** in **Find color or state…** and click **Choose color…**. This color is specific to file panels. **Selection background** controls the standard selection color. To set the region’s font, click **Choose font…**.

The **Source** column shows **Custom** for an override and **Inherited** for a shared value. **Reset color** restores inheritance for the selected color. **Reset font** does the same for the region’s font. Some controls use only a subset of the palette. **Inactive** and **Disabled** colors appear only in those states.

### Picking a control by clicking it

On **Fonts and colors**, start picking a control. Click the control in another FileCommander window, then choose its font or color. While picking a control, **Esc** cancels only the selection.

For each property, FileCommander uses the control’s own setting first, then the region’s setting, then the application default. Remove the individual override to restore inheritance.

FileCommander identifies a panel by its position across all tabs and windows. In identical windows without an explicit role, corresponding controls share the same override. Overlapping windows and changes in focus do not affect which control the override applies to.

For other widgets, FileCommander derives the ID from the class hierarchy and the widget’s position in the layout. For widgets outside a layout, creation order matters. Changes to the layout structure or that creation order can change the ID. If this happens, pick the control again and reapply its previous settings.

Clicking a table cell or a painted part of a widget selects the whole widget. Use its palette and any available special colors to adjust the contents.

### Customizing one panel

Alongside the 26 shared regions, **Region** lists individual controls for each of four panel positions. You can customize the path field, filter field, drive selector, status label, file list, column headers and directory tree. The main window also has separate entries for the command line, operations panel, menu bar and status bar.

To give the path field and file list in the second panel different backgrounds, follow these steps.

1. In **Region**, choose **Panel 2: path field**, select **Field and list background** and click **Choose color…**.
2. Choose **Panel 2: file list** and set a different color for **Field and list background**.

These settings apply to the second position across all tabs and windows. Other positions keep their own appearance. Use **Reset color** on each control separately to restore the path field’s color from **Path bar** and the file list’s color from **File panels**.

## Toolbar icons (Icon Pack)

The **Icon Pack** block at the top of **Settings → Interface → Toolbars & Icons** accepts icon libraries (`.icl`, `.dll`, `.exe`, `.ico`) and single images (`.png`, `.jpg`, `.jpeg`, `.bmp`, `.svg`), shows the icon count and the first icon previews, and names the target toolbar. **Apply Pack to Toolbar** assigns pack icons sequentially to the selected toolbar’s buttons and submenu items (separators are skipped); **Clear Custom Icons in Toolbar** removes custom button icons. Override a single button’s icon with **Set Icon...**.

The bundled `icons/` folder ships next to `filecommander.exe` (including the portable bundle). Files inside it are stored as relative `icons/...` paths, so moving the portable folder keeps the icons working; see [SMART-TOOLBARS.md](../SMART-TOOLBARS.md) (Russian).

## Total Commander schemes

**General → TC color scheme** includes 30 built-in schemes plus a clean scheme. Selecting a scheme immediately switches to **Custom (TC color scheme)**. To reapply the current scheme, click **Apply as Theme**. To import one, click **Load Scheme File...** and choose a TC color scheme `.ini` file.

FileCommander appends the scheme’s file color rules after existing rules. If a pattern already exists, your color takes precedence. New rules can accumulate as you preview multiple schemes. Click **Cancel** in **Settings** to discard the entire preview.
