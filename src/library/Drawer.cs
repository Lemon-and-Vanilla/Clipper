// The clip list that slides in beside the video, so another clip can be found without leaving the editor.
using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Input;

public partial class LibraryWindow {
    bool DrawerOpen { get { return Find<Border>("Drawer").Visibility == Visibility.Visible; } }
    bool choosingForUser;                                          // the selection is being set by us, not clicked

    void SetUpDrawer() {
        var list = Find<ListBox>("DrawerList"); var search = Find<TextBox>("DrawerSearch");
        list.ItemTemplate = new DataTemplate { VisualTree = new FrameworkElementFactory(typeof(DrawerItem)) };
        list.SelectionChanged += (s, e) => {
            var clip = list.SelectedItem as Clip;
            if (!choosingForUser && clip != null && (open == null || clip.Path != open.Path)) OpenClip(clip);
        };
        search.TextChanged += (s, e) => { Find<TextBlock>("DrawerHint").Visibility = search.Text == "" ? Visibility.Visible : Visibility.Collapsed; ShowDrawerClips(); };
        search.PreviewKeyDown += (s, e) => {
            if (e.Key == Key.Enter && list.Items.Count > 0) { list.SelectedIndex = 0; e.Handled = true; }
            if (e.Key == Key.Down && list.Items.Count > 0) {
                var item = list.ItemContainerGenerator.ContainerFromIndex(Math.Max(0, list.SelectedIndex)) as ListBoxItem;
                if (item != null) item.Focus();
                e.Handled = true;
            }
        };
        Find<Button>("OpenDrawer").Click += (s, e) => ShowDrawer(!DrawerOpen);
        Find<Button>("CloseDrawer").Click += (s, e) => ShowDrawer(false);
    }

    void ShowDrawer(bool on) {
        Find<Border>("Drawer").Visibility = on ? Visibility.Visible : Visibility.Collapsed;
        if (!on) { Find<TextBox>("DrawerSearch").Text = ""; Find<Button>("OpenDrawer").Focus(); return; }
        ShowDrawerClips();
        Find<TextBox>("DrawerSearch").Focus();
        Find<TextBox>("DrawerSearch").SelectAll();
    }

    IEnumerable<Clip> DrawerClips() { return clips.Where(c => Matches(c, Find<TextBox>("DrawerSearch").Text)); }
    // Every word has to appear somewhere in the name, game or date.
    static bool Matches(Clip c, string search) {
        string all = c.Name + " " + c.Game + " " + c.When;
        return search.Split(new[] { ' ' }, StringSplitOptions.RemoveEmptyEntries).All(w => all.IndexOf(w, StringComparison.CurrentCultureIgnoreCase) >= 0);
    }

    void ShowDrawerClips() {
        if (!DrawerOpen) return;
        var shown = DrawerClips().ToList();
        choosingForUser = true;
        Find<ListBox>("DrawerList").ItemsSource = shown;
        choosingForUser = false;
        Find<TextBlock>("DrawerCount").Text = shown.Count.ToString();
        Find<TextBlock>("DrawerEmpty").Visibility = shown.Count == 0 ? Visibility.Visible : Visibility.Collapsed;
        SelectInDrawer();
    }
    void SelectInDrawer() {
        var list = Find<ListBox>("DrawerList");
        if (!DrawerOpen || open == null) return;
        choosingForUser = true;
        list.SelectedItem = list.Items.Cast<Clip>().FirstOrDefault(c => c.Path == open.Path);
        if (list.SelectedItem != null) list.ScrollIntoView(list.SelectedItem);
        choosingForUser = false;
    }
}

public class DrawerItem : DockPanel {
    public DrawerItem() { DataContextChanged += (s, e) => Build(DataContext as Clip); }
    void Build(Clip clip) {
        Children.Clear();
        if (clip == null) return;
        var picture = new Image { Stretch = System.Windows.Media.Stretch.UniformToFill, HorizontalAlignment = HorizontalAlignment.Center, VerticalAlignment = VerticalAlignment.Center };
        var length = LibraryWindow.Text("", "caption", "text");
        var badge = new Border { Background = LibraryWindow.Color("surface-1"), CornerRadius = new CornerRadius(2), Padding = new Thickness(4, 0, 4, 0), Margin = new Thickness(4), HorizontalAlignment = HorizontalAlignment.Right, VerticalAlignment = VerticalAlignment.Bottom, Child = length, Visibility = Visibility.Collapsed };
        var frame = new Grid { Width = 112, Height = 63, ClipToBounds = true, Background = LibraryWindow.Color("surface-3"), Margin = new Thickness(0, 0, 12, 0) };
        frame.Children.Add(picture); frame.Children.Add(badge);
        Thumbs.Show(clip, this, 224, b => picture.Source = b, () => { length.Text = LibraryWindow.Clock(clip.Seconds); badge.Visibility = Visibility.Visible; });
        var name = LibraryWindow.Text(clip.Named ? clip.Name : clip.Game, "label", "text"); name.TextTrimming = TextTrimming.CharacterEllipsis;
        var when = LibraryWindow.Text(clip.When, "caption"); when.TextTrimming = TextTrimming.CharacterEllipsis; when.Margin = new Thickness(0, 2, 0, 0);
        var words = new StackPanel { VerticalAlignment = VerticalAlignment.Center };
        words.Children.Add(name);
        if (clip.Named) { var game = LibraryWindow.Text(clip.Game, "caption"); game.TextTrimming = TextTrimming.CharacterEllipsis; game.Margin = new Thickness(0, 2, 0, 0); words.Children.Add(game); }
        words.Children.Add(when);
        SetDock(frame, Dock.Left);
        Children.Add(frame); Children.Add(words);
        System.Windows.Automation.AutomationProperties.SetName(this, clip.Game + ", " + clip.Title);
    }
}
