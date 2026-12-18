/* Dolly overlay prototype - kit.js
 * A small DOM kit whose controls match Kara's Figma components
 * (Foundation page, the Size 34 variants used by the final drawers).
 * Global: window.Dolly.kit. Plain ES5-style code, classic <script>, works from file://.
 * Every constructor returns a real DOM element with a few extra methods (getValue, setValue, setDisabled ...).
 */
(function () {
  'use strict';

  var Dolly = window.Dolly = window.Dolly || {};
  var kit = Dolly.kit = {};
  var motion = Dolly.motion;          /* js/motion.js loads first: springs, the motion clock, instant / reduced */

  /* ------------------------------------------------------------------ icons
   * Exported from Figma with exportAsync SVG_STRING (files in assets/icons/), colours swapped for
   * currentColor so CSS sets them. Chevrons use the Figma vector box (4x7, 8x4) as their layout box.
   * The customization glyphs (grip, close, chevron-down, chevron-right-16, pop-out, dock-in, more, eye, eye-off,
   * lock, lock-open, layout, arrow-up, arrow-down) are not from Figma: they are drawn on a 16 px grid in the style
   * of the 16 px Figma icons (1 px stroke, round caps) by a small generator script. */
  var ICONS = /*@ICONS@*/{
    "camera": {"w":23,"h":23,"vb":"0 0 23 23","body":"<path d=\"M2.6154 6.2H6.6538L8.5923 3H14.4077L16.3462 6.2H20.3846C21.2731 6.2 22 6.92 22 7.8V17.4C22 18.28 21.2731 19 20.3846 19H2.6154C1.7269 19 1 18.28 1 17.4V7.8C1 6.92 1.7269 6.2 2.6154 6.2ZM11.5 8.76C13.6485 8.76 15.3769 10.472 15.3769 12.6C15.3769 14.728 13.6485 16.44 11.5 16.44C9.3515 16.44 7.6231 14.728 7.6231 12.6C7.6231 10.472 9.3515 8.76 11.5 8.76Z\" stroke-width=\"1.4\" stroke-linecap=\"round\" stroke-linejoin=\"round\" stroke=\"currentColor\"/>"},
    "follow": {"w":23,"h":23,"vb":"0 0 23 23","body":"<path d=\"M1 6V2.6C1 1.7 1.7 1 2.6 1H6M17 1H20.4C21.3 1 22 1.7 22 2.6V6M22 17V20.4C22 21.3 21.3 22 20.4 22H17M6 22H2.6C1.7 22 1 21.3 1 20.4V17M6.5 17.5C6.5 14.8 8.7 13.2 11.5 13.2C14.3 13.2 16.5 14.8 16.5 17.5M11.5 11.6C12.9359 11.6 14.1 10.4359 14.1 9C14.1 7.5641 12.9359 6.4 11.5 6.4C10.0641 6.4 8.9 7.5641 8.9 9C8.9 10.4359 10.0641 11.6 11.5 11.6Z\" stroke-width=\"1.4\" stroke-linecap=\"round\" stroke-linejoin=\"round\" stroke=\"currentColor\"/>"},
    "bone": {"w":23,"h":23,"vb":"0 0 23 23","body":"<path d=\"M6.6848 13.9993C6.459 13.5266 6.0968 13.1325 5.6448 12.8677C5.1928 12.603 4.6718 12.4798 4.1491 12.514C3.6264 12.5482 3.126 12.7383 2.7124 13.0598C2.2988 13.3812 1.991 13.8192 1.8288 14.3173C1.6666 14.8153 1.6574 15.3506 1.8024 15.854C1.9473 16.3573 2.2398 16.8057 2.6421 17.1412C3.0444 17.4767 3.538 17.6839 4.0592 17.7361C4.5804 17.7883 5.1053 17.6831 5.5661 17.4341C5.3171 17.8949 5.2119 18.4198 5.2641 18.941C5.3163 19.4622 5.5235 19.9558 5.859 20.3581C6.1945 20.7604 6.6429 21.0529 7.1462 21.1979C7.6496 21.3428 8.1849 21.3336 8.6829 21.1714C9.181 21.0092 9.619 20.7014 9.9404 20.2878C10.2619 19.8742 10.452 19.3738 10.4862 18.8511C10.5204 18.3284 10.3972 17.8074 10.1325 17.3554C9.8677 16.9034 9.4736 16.5412 9.0009 16.3154L16.3152 9.00108C16.541 9.47378 16.9032 9.86788 17.3552 10.1327C17.8072 10.3974 18.3282 10.5206 18.8509 10.4864C19.3736 10.4522 19.874 10.2621 20.2876 9.94058C20.7012 9.61918 21.009 9.18118 21.1712 8.68308C21.3334 8.18508 21.3426 7.64978 21.1977 7.14638C21.0527 6.64308 20.7602 6.19468 20.3579 5.85918C19.9556 5.52368 19.462 5.31648 18.9408 5.26428C18.4196 5.21208 17.8947 5.31728 17.4339 5.56628C17.6829 5.10548 17.7881 4.58058 17.7359 4.05938C17.6837 3.53818 17.4765 3.04458 17.141 2.64228C16.8055 2.23998 16.3571 1.94748 15.8538 1.80258C15.3504 1.65758 14.8151 1.66678 14.3171 1.82898C13.819 1.99118 13.381 2.29898 13.0596 2.71258C12.7381 3.12618 12.548 3.62658 12.5138 4.14928C12.4796 4.67198 12.6028 5.19298 12.8675 5.64498C13.1323 6.09698 13.5264 6.45918 13.9991 6.68498L6.6848 13.9993Z\" stroke-width=\"1.4\" stroke-linecap=\"round\" stroke-linejoin=\"round\" stroke=\"currentColor\"/>"},
    "look": {"w":23,"h":23,"vb":"0 0 23 23","body":"<path d=\"M1 12C3.3507 7.3333 7.1119 5 11.5 5C15.8881 5 19.6493 7.3333 22 12C19.6493 16.6667 15.8881 19 11.5 19C7.1119 19 3.3507 16.6667 1 12ZM11.5 8.8889C13.2239 8.8889 14.6343 10.2889 14.6343 12C14.6343 13.7111 13.2239 15.1111 11.5 15.1111C9.7761 15.1111 8.3657 13.7111 8.3657 12C8.3657 10.2889 9.7761 8.8889 11.5 8.8889Z\" stroke-width=\"1.4\" stroke-linecap=\"round\" stroke-linejoin=\"round\" stroke=\"currentColor\"/>"},
    "export": {"w":23,"h":23,"vb":"0 0 23 23","body":"<path d=\"M11.5 3.59375V15.0938M16.5313 10.0624L11.5 15.0938L6.4688 10.0624M4.3125 19.4062H18.6875\" stroke-width=\"1.4\" stroke-linecap=\"round\" stroke-linejoin=\"round\" stroke=\"currentColor\"/>"},
    "campaths": {"w":23,"h":23,"vb":"0 0 23 23","body":"<path d=\"M21.15 11.5L13.35 5.5H1.85V17.5H13.35L21.15 11.5ZM1.85 5.5L13.35 9.07513M13.35 5.5V9.07513M1.85 17.5L13.35 13.9249M13.35 9.07513L21.15 11.5M13.35 9.07513V13.9249M21.15 11.5L13.35 13.9249M13.35 13.9249V17.5\" stroke-width=\"1.4\" stroke-linecap=\"round\" stroke-linejoin=\"round\" stroke=\"currentColor\"/>"},
    "stage": {"w":20,"h":44,"vb":"0 0 20 44","body":"<path d=\"M7.40001 14.3999L6.30001 17.5999M11.3 14.3999L10.2 17.5999M14.9 14.3999L13.8 17.5999M6.20001 11.7999C4.30001 11.7999 3.10001 10.5999 3.10001 9.0999C3.10001 7.6999 4.20001 6.5999 5.60001 6.5999C6.10001 4.6999 7.80001 3.3999 9.80001 3.3999C12.1 3.3999 13.9 5.0999 14.1 7.1999C15.7 7.2999 16.9 8.4999 16.9 9.9999C16.9 10.9999 16.1 11.7999 15 11.7999H6.20001Z\" stroke-width=\"1.4\" stroke-linecap=\"round\" stroke-linejoin=\"round\" stroke=\"currentColor\"/><path d=\"M4.79999 33.3V38.7L9.99999 41.5L15.2 38.7V33.3L9.99999 30.5L4.79999 33.3ZM15.2 33.3L9.99999 35.9M9.99999 41.5V35.9M4.79999 33.3L9.99999 35.9M16.5 25.5V27.4M16.5 27.4V29.3M16.5 27.4H14.6M16.5 27.4H18.4\" stroke-width=\"1.4\" stroke-linecap=\"round\" stroke-linejoin=\"round\" stroke=\"currentColor\"/><path d=\"M2.5 22H17.5\" stroke-width=\"1.15\" stroke=\"currentColor\"/>"},
    "scene": {"w":20,"h":20,"vb":"0 0 20 20","body":"<path d=\"M4 5.60001H16M5.4 7.00001V14.4H6.8M5.4 10H6.8M8 10H16M8 14.4H16\" stroke-width=\"1.15\" stroke=\"currentColor\"/>"},
    "library": {"w":20,"h":20,"vb":"0 0 20 20","body":"<path d=\"M4.5 4.5H8.6V8.6H4.5V4.5ZM11.4 4.5H15.5V8.6H11.4V4.5ZM4.5 11.4H8.6V15.5H4.5V11.4ZM11.4 11.4H15.5V15.5H11.4V11.4Z\" stroke-width=\"1.15\" stroke=\"currentColor\"/>"},
    "weather": {"w":20,"h":20,"vb":"0 0 20 20","body":"<path d=\"M7.19955 13L5.69955 17.5M10.6996 13L9.39955 17.5M13.9996 13L12.7996 17.5M5.29955 10.8C4.99752 10.8021 4.69828 10.7421 4.42048 10.6235C4.14267 10.5049 3.89226 10.3305 3.68483 10.1109C3.4774 9.89136 3.3174 9.63145 3.2148 9.34737C3.1122 9.06329 3.0692 8.76112 3.08847 8.4597C3.10774 8.15827 3.18887 7.86404 3.3268 7.59534C3.46474 7.32663 3.65653 7.08921 3.89023 6.89786C4.12393 6.70651 4.39452 6.56533 4.68516 6.48312C4.9758 6.4009 5.28025 6.37942 5.57955 6.42C5.80554 5.44288 6.39034 4.5863 7.21808 4.02001C8.04581 3.45371 9.05608 3.21902 10.0487 3.36244C11.0413 3.50586 11.9438 4.01692 12.5774 4.79436C13.211 5.57179 13.5294 6.55887 13.4696 7.56C13.6537 7.2168 13.9256 6.92864 14.2575 6.72493C14.5895 6.52123 14.9695 6.4093 15.3589 6.40057C15.7482 6.39183 16.1329 6.48662 16.4737 6.67524C16.8144 6.86385 17.099 7.13954 17.2983 7.47413C17.4976 7.80873 17.6045 8.19023 17.6081 8.57967C17.6117 8.96912 17.5119 9.35253 17.3188 9.69075C17.1257 10.029 16.8463 10.3099 16.5091 10.5048C16.1719 10.6996 15.789 10.8015 15.3996 10.8H5.29955Z\" stroke-width=\"1.15\" stroke=\"currentColor\"/>"},
    "rig": {"w":23,"h":23,"vb":"0 0 23 23","body":"<path d=\"M11.5 7.6002V9.0002M11.5 9.0002V13.6002M11.5 9.0002L7.29999 10.8002L4.79999 7.2002M11.5 9.0002L15.5 11.5002L18 14.6002M11.5 13.6002L8.69999 17.3002L8.99999 21.2002M11.5 13.6002L14.6 16.7002L16.6 20.5002\" stroke-width=\"1.4\" stroke-linecap=\"round\" stroke-linejoin=\"round\" stroke=\"currentColor\"/><path d=\"M14 4.3999C14 5.78061 12.8807 6.8999 11.5 6.8999C10.1193 6.8999 9 5.78061 9 4.3999C9 3.01919 10.1193 1.8999 11.5 1.8999C12.8807 1.8999 14 3.01919 14 4.3999Z\" stroke-width=\"1.4\" stroke=\"currentColor\"/><path d=\"M7.29998 12.2501C8.10079 12.2501 8.74998 11.6009 8.74998 10.8001C8.74998 9.99928 8.10079 9.3501 7.29998 9.3501C6.49916 9.3501 5.84998 9.99928 5.84998 10.8001C5.84998 11.6009 6.49916 12.2501 7.29998 12.2501Z\" fill=\"currentColor\"/><path d=\"M15.5 12.9498C16.3008 12.9498 16.95 12.3006 16.95 11.4998C16.95 10.699 16.3008 10.0498 15.5 10.0498C14.6992 10.0498 14.05 10.699 14.05 11.4998C14.05 12.3006 14.6992 12.9498 15.5 12.9498Z\" fill=\"currentColor\"/><path d=\"M11.5 15.0499C12.3008 15.0499 12.95 14.4007 12.95 13.5999C12.95 12.7991 12.3008 12.1499 11.5 12.1499C10.6992 12.1499 10.05 12.7991 10.05 13.5999C10.05 14.4007 10.6992 15.0499 11.5 15.0499Z\" fill=\"currentColor\"/><path d=\"M8.7 18.7501C9.50081 18.7501 10.15 18.1009 10.15 17.3001C10.15 16.4993 9.50081 15.8501 8.7 15.8501C7.89919 15.8501 7.25 16.4993 7.25 17.3001C7.25 18.1009 7.89919 18.7501 8.7 18.7501Z\" fill=\"currentColor\"/><path d=\"M14.6 18.15C15.4008 18.15 16.05 17.5008 16.05 16.7C16.05 15.8992 15.4008 15.25 14.6 15.25C13.7992 15.25 13.15 15.8992 13.15 16.7C13.15 17.5008 13.7992 18.15 14.6 18.15Z\" fill=\"currentColor\"/>"},
    "settings": {"w":20,"h":20,"vb":"0 0 20 20","body":"<path d=\"M13.9008 10C13.9008 10.5122 13.7999 11.0193 13.6039 11.4925C13.4079 11.9656 13.1206 12.3956 12.7585 12.7577C12.3963 13.1199 11.9664 13.4071 11.4932 13.6031C11.0201 13.7991 10.5129 13.9 10.0008 13.9M13.9008 10C13.9008 9.48784 13.7999 8.9807 13.6039 8.50753C13.4079 8.03437 13.1206 7.60443 12.7585 7.24228C12.3963 6.88013 11.9664 6.59286 11.4932 6.39687C11.0201 6.20088 10.5129 6.1 10.0008 6.1M13.9008 10H16.5008M10.0008 13.9C9.48863 13.9 8.98149 13.7991 8.50832 13.6031C8.03515 13.4071 7.60521 13.1199 7.24306 12.7577C6.88092 12.3956 6.59364 11.9656 6.39765 11.4925C6.20166 11.0193 6.10078 10.5122 6.10078 10M10.0008 13.9V16.5M6.10078 10C6.10078 9.48784 6.20166 8.9807 6.39765 8.50753C6.59364 8.03437 6.88092 7.60443 7.24306 7.24228C7.60521 6.88013 8.03515 6.59286 8.50832 6.39687C8.98149 6.20088 9.48863 6.1 10.0008 6.1M6.10078 10H3.80078M10.0008 6.1V4M5.60078 5.6L7.20078 7.2M14.4008 5.6L12.8008 7.2M5.60078 14.4L7.20078 12.8M14.4008 14.4L12.8008 12.8M11.5008 10C11.5008 10.3978 11.3427 10.7794 11.0614 11.0607C10.7801 11.342 10.3986 11.5 10.0008 11.5C9.60296 11.5 9.22143 11.342 8.94012 11.0607C8.65882 10.7794 8.50078 10.3978 8.50078 10C8.50078 9.60218 8.65882 9.22064 8.94012 8.93934C9.22143 8.65804 9.60296 8.5 10.0008 8.5C10.3986 8.5 10.7801 8.65804 11.0614 8.93934C11.3427 9.22064 11.5008 9.60218 11.5008 10Z\" stroke-width=\"1.15\" stroke=\"currentColor\"/>"},
    "undo": {"w":16,"h":16,"vb":"0 0 16 16","body":"<path d=\"M6.00016 9.33333L3.3335 6.66667L6.00016 4\" stroke-linecap=\"round\" stroke-linejoin=\"round\" stroke=\"currentColor\"/><path d=\"M3.3335 6.66667H10.6668C11.3741 6.66667 12.0524 6.94762 12.5524 7.44772C13.0525 7.94782 13.3335 8.62609 13.3335 9.33334C13.3335 10.0406 13.0525 10.7189 12.5524 11.219C12.0524 11.7191 11.3741 12 10.6668 12H10.0002\" stroke-linecap=\"round\" stroke-linejoin=\"round\" stroke=\"currentColor\"/>"},
    "redo": {"w":16,"h":16,"vb":"0 0 16 16","body":"<path d=\"M10 9.33333L12.6667 6.66667L10 4\" stroke-linecap=\"round\" stroke-linejoin=\"round\" stroke=\"currentColor\"/><path d=\"M12.6665 6.66667H5.33317C4.62593 6.66667 3.94765 6.94762 3.44755 7.44772C2.94746 7.94782 2.6665 8.62609 2.6665 9.33334C2.6665 10.0406 2.94746 10.7189 3.44755 11.219C3.94765 11.7191 4.62593 12 5.33317 12H5.99984\" stroke-linecap=\"round\" stroke-linejoin=\"round\" stroke=\"currentColor\"/>"},
    "seek": {"w":16,"h":16,"vb":"0 0 16 16","body":"<path d=\"M2 3.33333V12.6667L7.33333 8L2 3.33333Z\" stroke-linecap=\"round\" stroke-linejoin=\"round\" stroke=\"currentColor\"/><path d=\"M9.3335 3.33333V12.6667L14.6668 8L9.3335 3.33333Z\" stroke-linecap=\"round\" stroke-linejoin=\"round\" stroke=\"currentColor\"/>"},
    "replace": {"w":16,"h":16,"vb":"0 0 16 16","body":"<path d=\"M2 2.66667C2 2.48986 2.07024 2.32029 2.19526 2.19526C2.32029 2.07024 2.48986 2 2.66667 2H5.33333C5.51014 2 5.67971 2.07024 5.80474 2.19526C5.92976 2.32029 6 2.48986 6 2.66667V5.33333C6 5.51014 5.92976 5.67971 5.80474 5.80474C5.67971 5.92976 5.51014 6 5.33333 6H2.66667C2.48986 6 2.32029 5.92976 2.19526 5.80474C2.07024 5.67971 2 5.51014 2 5.33333V2.66667Z\" stroke-linecap=\"round\" stroke-linejoin=\"round\" stroke=\"currentColor\"/><path d=\"M10 10.6667C10 10.4899 10.0702 10.3203 10.1953 10.1953C10.3203 10.0702 10.4899 10 10.6667 10H13.3333C13.5101 10 13.6797 10.0702 13.8047 10.1953C13.9298 10.3203 14 10.4899 14 10.6667V13.3333C14 13.5101 13.9298 13.6797 13.8047 13.8047C13.6797 13.9298 13.5101 14 13.3333 14H10.6667C10.4899 14 10.3203 13.9298 10.1953 13.8047C10.0702 13.6797 10 13.5101 10 13.3333V10.6667Z\" stroke-linecap=\"round\" stroke-linejoin=\"round\" stroke=\"currentColor\"/><path d=\"M13.9998 7.33333V5.33333C13.9998 4.97971 13.8594 4.64057 13.6093 4.39052C13.3593 4.14048 13.0201 4 12.6665 4H8.6665M10.6665 2L8.6665 4L10.6665 6\" stroke-linecap=\"round\" stroke-linejoin=\"round\" stroke=\"currentColor\"/><path d=\"M2 8.66667V10.6667C2 11.0203 2.14048 11.3594 2.39052 11.6095C2.64057 11.8595 2.97971 12 3.33333 12H7.33333M5.33333 14L7.33333 12L5.33333 10\" stroke-linecap=\"round\" stroke-linejoin=\"round\" stroke=\"currentColor\"/>"},
    "trash": {"w":16,"h":16,"vb":"0 0 16 16","body":"<path d=\"M2.6665 4.66667H13.3332\" stroke-linecap=\"round\" stroke-linejoin=\"round\" stroke=\"currentColor\"/><path d=\"M6.6665 7.33333V11.3333\" stroke-linecap=\"round\" stroke-linejoin=\"round\" stroke=\"currentColor\"/><path d=\"M9.3335 7.33333V11.3333\" stroke-linecap=\"round\" stroke-linejoin=\"round\" stroke=\"currentColor\"/><path d=\"M3.3335 4.66667L4.00016 12.6667C4.00016 13.0203 4.14064 13.3594 4.39069 13.6095C4.64074 13.8595 4.97987 14 5.3335 14H10.6668C11.0205 14 11.3596 13.8595 11.6096 13.6095C11.8597 13.3594 12.0002 13.0203 12.0002 12.6667L12.6668 4.66667\" stroke-linecap=\"round\" stroke-linejoin=\"round\" stroke=\"currentColor\"/><path d=\"M6 4.66667V2.66667C6 2.48986 6.07024 2.32029 6.19526 2.19526C6.32029 2.07024 6.48986 2 6.66667 2H9.33333C9.51014 2 9.67971 2.07024 9.80474 2.19526C9.92976 2.32029 10 2.48986 10 2.66667V4.66667\" stroke-linecap=\"round\" stroke-linejoin=\"round\" stroke=\"currentColor\"/>"},
    "reset": {"w":16,"h":16,"vb":"0 0 16 16","body":"<path d=\"M13.3332 7.33333C13.1701 6.16014 12.6259 5.0731 11.7843 4.23966C10.9426 3.40621 9.85034 2.8726 8.67562 2.72103C7.50089 2.56945 6.30892 2.80831 5.2833 3.40082C4.25769 3.99333 3.45534 4.90662 2.99984 5.99999M2.6665 3.33333V5.99999H5.33317\" stroke-linecap=\"round\" stroke-linejoin=\"round\" stroke=\"currentColor\"/><path d=\"M2.6665 8.66667C2.82954 9.83986 3.37379 10.9269 4.21541 11.7603C5.05703 12.5938 6.14933 13.1274 7.32406 13.279C8.49878 13.4305 9.69076 13.1917 10.7164 12.5992C11.742 12.0067 12.5443 11.0934 12.9998 10M13.3332 12.6667V10H10.6665\" stroke-linecap=\"round\" stroke-linejoin=\"round\" stroke=\"currentColor\"/>"},
    "info": {"w":13,"h":13,"vb":"0 0 13 13","body":"<path d=\"M12.5 6.5C12.5 9.81371 9.81371 12.5 6.5 12.5C3.18629 12.5 0.5 9.81371 0.5 6.5C0.5 3.18629 3.18629 0.5 6.5 0.5C9.81371 0.5 12.5 3.18629 12.5 6.5Z\" stroke=\"currentColor\"/><path d=\"M6.5 5.59961V9.19961\" stroke-width=\"1.1\" stroke-linecap=\"round\" stroke=\"currentColor\"/><path d=\"M6.50005 4.6998C6.88665 4.6998 7.20005 4.3864 7.20005 3.9998C7.20005 3.61321 6.88665 3.2998 6.50005 3.2998C6.11345 3.2998 5.80005 3.61321 5.80005 3.9998C5.80005 4.3864 6.11345 4.6998 6.50005 4.6998Z\" fill=\"currentColor\"/>"},
    "chevron-left": {"w":4,"h":7,"vb":"0.5 0.5 4 7","body":"<path d=\"M4.5 0.5L0.5 4L4.5 7.5\" stroke-linecap=\"round\" stroke-linejoin=\"round\" stroke=\"currentColor\"/>"},
    "chevron-right": {"w":4,"h":7,"vb":"0.5 0.5 4 7","body":"<path d=\"M0.5 0.5L4.5 4L0.5 7.5\" stroke-linecap=\"round\" stroke-linejoin=\"round\" stroke=\"currentColor\"/>"},
    "dropdown-chevron": {"w":8,"h":4,"vb":"0.7 0.7 8 4","body":"<path d=\"M0.699951 0.700195L4.69995 4.7002L8.69995 0.700195\" stroke-width=\"1.4\" stroke-linecap=\"round\" stroke-linejoin=\"round\" stroke=\"currentColor\"/>"},
    "disclosure-collapsed": {"w":8,"h":8,"vb":"0 0 8 8","body":"<path d=\"M3 1.5L5.5 4L3 6.5\" stroke-width=\"1.4\" stroke-linecap=\"round\" stroke-linejoin=\"round\" stroke=\"currentColor\"/>"},
    "disclosure-expanded": {"w":8,"h":8,"vb":"0 0 8 8","body":"<path d=\"M1.5 3L4 5.5L6.5 3\" stroke-width=\"1.4\" stroke-linecap=\"round\" stroke-linejoin=\"round\" stroke=\"currentColor\"/>"},
    "check": {"w":12,"h":12,"vb":"0 0 12 12","body":"<path d=\"M3 6L5 8L9 4\" stroke=\"currentColor\"/>"},
    "grip": {"w":16,"h":16,"vb":"0 0 16 16","body":"<circle cx=\"6\" cy=\"3\" r=\"1\" fill=\"currentColor\"/><circle cx=\"10\" cy=\"3\" r=\"1\" fill=\"currentColor\"/><circle cx=\"6\" cy=\"8\" r=\"1\" fill=\"currentColor\"/><circle cx=\"10\" cy=\"8\" r=\"1\" fill=\"currentColor\"/><circle cx=\"6\" cy=\"13\" r=\"1\" fill=\"currentColor\"/><circle cx=\"10\" cy=\"13\" r=\"1\" fill=\"currentColor\"/>"},
    "close": {"w":16,"h":16,"vb":"0 0 16 16","body":"<path d=\"M4 4L12 12M12 4L4 12\" stroke-linecap=\"round\" stroke-linejoin=\"round\" stroke=\"currentColor\"/>"},
    "chevron-down": {"w":16,"h":16,"vb":"0 0 16 16","body":"<path d=\"M4 6L8 10L12 6\" stroke-linecap=\"round\" stroke-linejoin=\"round\" stroke=\"currentColor\"/>"},
    "chevron-right-16": {"w":16,"h":16,"vb":"0 0 16 16","body":"<path d=\"M6 4L10 8L6 12\" stroke-linecap=\"round\" stroke-linejoin=\"round\" stroke=\"currentColor\"/>"},
    "pop-out": {"w":16,"h":16,"vb":"0 0 16 16","body":"<path d=\"M7.5 12.5H4A1.5 1.5 0 0 1 2.5 11V5A1.5 1.5 0 0 1 4 3.5H12A1.5 1.5 0 0 1 13.5 5V7.5M10.5 9.5H12.5A1 1 0 0 1 13.5 10.5V11.5A1 1 0 0 1 12.5 12.5H10.5A1 1 0 0 1 9.5 11.5V10.5A1 1 0 0 1 10.5 9.5ZM4.5 5.5L7.5 8.5M5.5 8.5H7.5V6.5\" stroke-linecap=\"round\" stroke-linejoin=\"round\" stroke=\"currentColor\"/>"},
    "dock-in": {"w":16,"h":16,"vb":"0 0 16 16","body":"<path d=\"M7.5 12.5H4A1.5 1.5 0 0 1 2.5 11V5A1.5 1.5 0 0 1 4 3.5H12A1.5 1.5 0 0 1 13.5 5V7.5M10.5 9.5H12.5A1 1 0 0 1 13.5 10.5V11.5A1 1 0 0 1 12.5 12.5H10.5A1 1 0 0 1 9.5 11.5V10.5A1 1 0 0 1 10.5 9.5ZM4.5 5.5L7.5 8.5M4.5 7.5V5.5H6.5\" stroke-linecap=\"round\" stroke-linejoin=\"round\" stroke=\"currentColor\"/>"},
    "more": {"w":16,"h":16,"vb":"0 0 16 16","body":"<circle cx=\"3\" cy=\"8\" r=\"1.25\" fill=\"currentColor\"/><circle cx=\"8\" cy=\"8\" r=\"1.25\" fill=\"currentColor\"/><circle cx=\"13\" cy=\"8\" r=\"1.25\" fill=\"currentColor\"/>"},
    "eye": {"w":16,"h":16,"vb":"0 0 16 16","body":"<path d=\"M14.5 8C12.77 11 10.6 12.5 8 12.5C5.4 12.5 3.23 11 1.5 8C3.23 5 5.4 3.5 8 3.5C10.6 3.5 12.77 5 14.5 8ZM9.5 8A1.5 1.5 0 1 1 6.5 8A1.5 1.5 0 0 1 9.5 8Z\" stroke-linecap=\"round\" stroke-linejoin=\"round\" stroke=\"currentColor\"/>"},
    "eye-off": {"w":16,"h":16,"vb":"0 0 16 16","body":"<path d=\"M11.46 11.46C10.4 12.15 9.25 12.5 8 12.5C5.4 12.5 3.23 11 1.5 8C2.4 6.45 3.41 5.29 4.54 4.54M6.36 3.71C6.89 3.57 7.43 3.5 8 3.5C10.6 3.5 12.77 5 14.5 8C14.02 8.83 13.51 9.54 12.96 10.14M6.94 6.94A1.5 1.5 0 0 0 9.06 9.06M2.5 2.5L13.5 13.5\" stroke-linecap=\"round\" stroke-linejoin=\"round\" stroke=\"currentColor\"/>"},
    "lock": {"w":16,"h":16,"vb":"0 0 16 16","body":"<path d=\"M5 7.5H11A1.5 1.5 0 0 1 12.5 9V12A1.5 1.5 0 0 1 11 13.5H5A1.5 1.5 0 0 1 3.5 12V9A1.5 1.5 0 0 1 5 7.5ZM5.5 7.5V5A2.5 2.5 0 0 1 10.5 5V7.5\" stroke-linecap=\"round\" stroke-linejoin=\"round\" stroke=\"currentColor\"/><circle cx=\"8\" cy=\"10.5\" r=\"1\" fill=\"currentColor\"/>"},
    "lock-open": {"w":16,"h":16,"vb":"0 0 16 16","body":"<path d=\"M5 7.5H11A1.5 1.5 0 0 1 12.5 9V12A1.5 1.5 0 0 1 11 13.5H5A1.5 1.5 0 0 1 3.5 12V9A1.5 1.5 0 0 1 5 7.5ZM5.5 7.5V4A2.5 2.5 0 0 1 10.5 4V4.5\" stroke-linecap=\"round\" stroke-linejoin=\"round\" stroke=\"currentColor\"/><circle cx=\"8\" cy=\"10.5\" r=\"1\" fill=\"currentColor\"/>"},
    "layout": {"w":16,"h":16,"vb":"0 0 16 16","body":"<path d=\"M3.5 2.5H5.5A1 1 0 0 1 6.5 3.5V6.5A1 1 0 0 1 5.5 7.5H3.5A1 1 0 0 1 2.5 6.5V3.5A1 1 0 0 1 3.5 2.5ZM3.5 10.5H5.5A1 1 0 0 1 6.5 11.5V12.5A1 1 0 0 1 5.5 13.5H3.5A1 1 0 0 1 2.5 12.5V11.5A1 1 0 0 1 3.5 10.5ZM10.5 2.5H12.5A1 1 0 0 1 13.5 3.5V4.5A1 1 0 0 1 12.5 5.5H10.5A1 1 0 0 1 9.5 4.5V3.5A1 1 0 0 1 10.5 2.5ZM10.5 8.5H12.5A1 1 0 0 1 13.5 9.5V12.5A1 1 0 0 1 12.5 13.5H10.5A1 1 0 0 1 9.5 12.5V9.5A1 1 0 0 1 10.5 8.5Z\" stroke-linecap=\"round\" stroke-linejoin=\"round\" stroke=\"currentColor\"/>"},
    "arrow-up": {"w":16,"h":16,"vb":"0 0 16 16","body":"<path d=\"M7.5 3.5V12.5M3.5 7.5L7.5 3.5L11.5 7.5\" stroke-linecap=\"round\" stroke-linejoin=\"round\" stroke=\"currentColor\"/>"},
    "arrow-down": {"w":16,"h":16,"vb":"0 0 16 16","body":"<path d=\"M7.5 3.5V12.5M3.5 8.5L7.5 12.5L11.5 8.5\" stroke-linecap=\"round\" stroke-linejoin=\"round\" stroke=\"currentColor\"/>"}
  };

  function icon(name, opts) {
    var d = ICONS[name];
    if (!d) throw new Error('Dolly.kit.icon: unknown icon "' + name + '"');
    var size = opts && opts.size;
    var w = size || d.w, hgt = size ? size * d.h / d.w : d.h;
    var t = document.createElement('span');
    t.innerHTML = '<svg xmlns="http://www.w3.org/2000/svg" width="' + w + '" height="' + hgt + '" viewBox="' + d.vb +
      '" fill="none" aria-hidden="true" focusable="false" style="overflow:visible">' + d.body + '</svg>';
    var svg = t.firstChild;
    svg.setAttribute('class', 'dk-icon dk-icon--' + name);
    return svg;
  }
  kit.icon = icon;
  kit.iconNames = function () { return Object.keys(ICONS); };

  /* ------------------------------------------------------------------ helpers */
  function h(tag, props, kids) {
    var el = document.createElement(tag);
    if (props) {
      for (var k in props) {
        if (!Object.prototype.hasOwnProperty.call(props, k)) continue;
        var v = props[k];
        if (v === null || v === undefined || v === false) continue;
        if (k === 'class') el.className = v;
        else if (k === 'text') el.textContent = v;
        else if (k === 'style' && typeof v === 'object') { for (var s in v) el.style[s] = v[s]; }
        else if (k === 'dataset') { for (var dk in v) el.dataset[dk] = v[dk]; }
        else if (k.slice(0, 2) === 'on' && typeof v === 'function') el.addEventListener(k.slice(2), v);
        else el.setAttribute(k, v === true ? '' : v);
      }
    }
    append(el, kids);
    return el;
  }
  function append(el, kids) {
    if (kids === null || kids === undefined || kids === false) return el;
    if (!Array.isArray(kids)) kids = [kids];
    for (var i = 0; i < kids.length; i++) {
      var c = kids[i];
      if (c === null || c === undefined || c === false) continue;
      if (Array.isArray(c)) append(el, c);
      else el.appendChild(typeof c === 'string' || typeof c === 'number' ? document.createTextNode(String(c)) : c);
    }
    return el;
  }
  kit.h = h;
  kit.append = append;

  function px(v) { return typeof v === 'number' ? v + 'px' : v; }
  function num(v, d) { return typeof v === 'number' && isFinite(v) ? v : d; }
  function clamp(v, a, b) { return v < a ? a : v > b ? b : v; }
  kit.clamp = clamp;

  function sizeTo(el, width) {
    if (width === undefined || width === null) return;
    if (width === 'fill') { el.style.flex = '1 1 auto'; el.style.minWidth = '0'; el.classList.add('is-fill'); }
    else el.style.width = px(width);
  }

  /* Layers live at the end of <body> so menus, tooltips and toasts render above drawers and floating panels. */
  function layer(name) {
    var id = 'dk-layer-' + name;
    var el = document.getElementById(id);
    if (!el) { el = h('div', { id: id, 'class': 'dk-layer dk-layer--' + name }); document.body.appendChild(el); }
    return el;
  }
  kit.layer = layer;

  /* Number formatting. format: function(v) -> text | number of decimals | printf style '%.2f' ('%.2fx', '%.0f°').
   * unit is appended: 'x', '%', '°' directly, anything else after a space ('u' -> '250 u'). */
  function decimalsOf(step) {
    if (!step) return 2;
    var s = String(step);
    if (s.indexOf('e-') > 0) return parseInt(s.split('e-')[1], 10);
    var i = s.indexOf('.');
    return i < 0 ? 0 : s.length - i - 1;
  }
  function formatter(format, step, unit) {
    var f;
    if (typeof format === 'function') f = format;
    else if (typeof format === 'number') f = function (v) { return v.toFixed(format); };
    else if (typeof format === 'string' && /%(\.\d+)?[fd]/.test(format)) {
      f = function (v) {
        return format.replace(/%(?:\.(\d+))?([fd])/, function (m, d, t) { return t === 'd' ? String(Math.round(v)) : v.toFixed(d ? +d : 6); });
      };
    } else { var dec = decimalsOf(step); f = function (v) { return v.toFixed(dec); }; }
    var u = unit ? (/^[x%°]/.test(unit) ? unit : ' ' + unit) : '';
    var full = function (v) { return f(v) + u; };
    full.bare = function (v) {
      var t = f(v);
      return String(t).replace(/[^0-9.+\-eE]+$/, '');
    };
    return full;
  }
  kit.formatter = formatter;
  function parseNum(text) {
    var v = parseFloat(String(text).replace(',', '.').replace(/[^0-9.+\-eE]/g, ' ').trim().split(/\s+/)[0]);
    return isFinite(v) ? v : NaN;
  }

  function modsOf(e) {
    var fine = !!e.ctrlKey, fast = !!e.shiftKey && !e.ctrlKey, alt = !!e.altKey;
    return { fine: fine, fast: fast, alt: alt, key: (e.ctrlKey ? 1 : 0) | (e.shiftKey ? 2 : 0) | (e.altKey ? 4 : 0) };
  }
  /* A "clean" step for Alt snapping: one tenth of the range rounded to 1, 2 or 5 x 10^n. */
  function niceStep(range) {
    if (!(range > 0)) return 1;
    var raw = range / 10, p = Math.pow(10, Math.floor(Math.log(raw) / Math.LN10)), m = raw / p;
    return (m < 1.5 ? 1 : m < 3.5 ? 2 : m < 7.5 ? 5 : 10) * p;
  }
  function quantize(v, step) {
    if (!step) return v;
    var q = Math.round(v / step) * step;
    return parseFloat(q.toFixed(Math.min(10, decimalsOf(step) + 2)));
  }

  /* ------------------------------------------------------------------ motion helpers (UX4)
   * Movement is a spring from Dolly.motion (tokens by name); colour and opacity are CSS transitions whose numbers
   * live in css/kit.css :root. Nothing here types a duration: a time that JS needs is read from the CSS token. */
  var cssCache = {};
  function cssNum(name, fallback) {
    if (cssCache[name] !== undefined) return cssCache[name];
    var v = '';
    try { v = getComputedStyle(document.documentElement).getPropertyValue(name).trim(); } catch (e) { v = ''; }
    var n = parseFloat(v);
    if (!isFinite(n)) return fallback;                       /* not cached: the stylesheet may not be in yet */
    if (/[0-9.]s$/.test(v) && !/ms$/.test(v)) n *= 1000;     /* times are kept in ms */
    cssCache[name] = n;
    return n;
  }
  /* no movement at all: the self test (instant) and reduced motion. Colour and opacity changes stay. */
  function noMove() { return !!(motion.instant || motion.reduced); }
  /* UX5: was the last input a key? What a key does is simply there (ENGINE.md, Motion, principle 9); what a pointer
   * does travels. For changes that reach a control through the store, where the event itself is out of reach (the
   * hint under EXR, the Campaths list). A pointer press clears it, so Ctrl + click is a click. */
  var keyed = false;
  window.addEventListener('keydown', function () { keyed = true; }, true);
  window.addEventListener('pointerdown', function () { keyed = false; }, true);
  kit.keyed = function () { return keyed; };
  function clock() { return motion.now(); }
  /* a timer on the motion clock (a film can step it); plain setTimeout if the engine has none */
  function after(ms, fn) {
    if (typeof motion.after === 'function') return motion.after(ms / 1000, fn);
    var id = setTimeout(fn, ms);
    return { cancel: function () { clearTimeout(id); } };
  }
  function flush(el) { return el.offsetWidth; }
  /* after a motion nothing is left on the element: not even an empty style attribute */
  function tidy(el) { if (el && el.getAttribute('style') === '') el.removeAttribute('style'); }
  /* A layer that appears: it starts at its .is-entering look (opacity 0, a little small, no transition) and the
   * class comes off after one style flush, so the CSS transition carries it to rest from there. */
  function enter(el) {
    if (motion.instant) return;
    el.classList.add('is-entering');
    flush(el);
    el.classList.remove('is-entering');
  }
  /* A layer that leaves: .is-leaving fades it (it takes no clicks meanwhile), then it is removed. */
  function leave(el, ms) {
    function gone() { if (el.parentNode) el.parentNode.removeChild(el); }
    if (motion.instant || !el.parentNode) { gone(); return; }
    el.classList.remove('is-entering');
    el.classList.add('is-leaving');
    el.setAttribute('aria-hidden', 'true');
    try { el.inert = true; } catch (e) { /* older engines: pointer-events: none does it */ }
    after(ms + 30, gone);
  }

  /* What the user used last: a menu opened from the keyboard appears at once, without the enter animation. */
  var lastInput = 'pointer';
  window.addEventListener('keydown', function (e) { if (e.key !== 'Control' && e.key !== 'Shift' && e.key !== 'Alt' && e.key !== 'Meta') lastInput = 'key'; }, true);
  window.addEventListener('pointerdown', function () { lastInput = 'pointer'; }, true);

  /* ------------------------------------------------------------------ press feedback
   * .is-pressed goes on a control at pointer-down, in the same frame (css/kit.css: pressed colour at once, the
   * control gives a little), and comes off at the release, but not before --t-press-hold has passed, so a very fast
   * click still shows it. Nothing waits for it: the click acts when it happens. Pointer only: a key press never
   * moves anything. kit.pressable(selector) adds more controls. */
  var PRESS = ['.dk-btn', '.dk-tbtn', '.dk-ibtn', '.dk-chev', '.dk-check'];
  var pressed = null;
  function releasePress() {
    var p = pressed;
    if (!p) return;
    pressed = null;
    var held = clock() - p.t;                                  /* (negative if a film swapped the clock: then no hold) */
    var wait = held >= 0 ? cssNum('--t-press-hold', 100) - held : 0;
    function off() { if (!pressed || pressed.el !== p.el) p.el.classList.remove('is-pressed', 'is-wide'); }
    if (wait > 0 && !motion.instant) after(wait, off); else off();
  }
  document.addEventListener('pointerdown', function (e) {
    if (e.button !== 0 || !e.target || !e.target.closest) return;
    var el = e.target.closest(PRESS.join(','));
    releasePress();
    if (!el || el.disabled || el.classList.contains('is-disabled') || el.getAttribute('aria-disabled') === 'true') return;
    el.classList.add('is-pressed');
    if (el.offsetWidth > cssNum('--press-wide-at', 200)) el.classList.add('is-wide');
    pressed = { el: el, t: clock() };
  }, true);
  window.addEventListener('pointerup', releasePress, true);
  window.addEventListener('pointercancel', releasePress, true);
  window.addEventListener('blur', releasePress);
  kit.pressable = function (selector) { if (selector && PRESS.indexOf(selector) < 0) PRESS.push(selector); };

  /* Window-level pointer tracking (works with synthetic PointerEvents, no pointer capture needed). */
  function track(onMove, onEnd) {
    /* a mouse move with no button held means the release happened outside the window: end there */
    function mv(e) { if (e.pointerType === 'mouse' && e.buttons === 0) { up(e); return; } onMove(e); }
    function up(e) { cleanup(); onEnd(e, false); }
    function cancel(e) { cleanup(); onEnd(e, true); }
    function cleanup() {
      window.removeEventListener('pointermove', mv, true);
      window.removeEventListener('pointerup', up, true);
      window.removeEventListener('pointercancel', cancel, true);
      window.removeEventListener('blur', cancel);
    }
    window.addEventListener('pointermove', mv, true);
    window.addEventListener('pointerup', up, true);
    window.addEventListener('pointercancel', cancel, true);
    window.addEventListener('blur', cancel);          /* (the window lost focus: a cancel, as the rail and section drags do) */
    return cleanup;
  }
  kit.trackPointer = track;

  /* ------------------------------------------------------------------ tooltip (Overlay / Tooltip, Dolly / Info bubble) */
  /* Motion (UX4). The first tooltip waits for its delay, then fades in from a slightly smaller size, 2 px nearer to
   * its control (it grows out of the control). It leaves by fading, faster. While tooltips are "warm" (one is
   * showing, or one went away by itself less than --t-tip-warm ago) the next one is simply there: no delay, no
   * animation. Keyboard focus shows it at once. Never two at a time. */
  var tipEl = null, tipTimer = null, tipOwner = null, tipsPaused = false, tipFading = null, tipGone = -1e12;
  function tipWarm() { var since = clock() - tipGone; return !!tipEl || (since >= 0 && since < cssNum('--t-tip-warm', 300)); }
  function clearTipTimer() { if (tipTimer) { tipTimer.cancel(); tipTimer = null; } }
  function dropFading() { if (tipFading && tipFading.parentNode) tipFading.parentNode.removeChild(tipFading); tipFading = null; }
  function showTip(anchor, text, animate) {
    var warm = tipWarm();
    clearTipTimer();
    if (tipEl && tipEl.parentNode) tipEl.parentNode.removeChild(tipEl);     /* the one that was showing goes at once */
    tipEl = null; tipOwner = null;
    dropFading();
    if (!text || tipsPaused) return;
    tipOwner = anchor;
    tipEl = h('div', { 'class': 'dk-tip', role: 'tooltip', text: typeof text === 'function' ? text() : text });
    layer('tooltip').appendChild(tipEl);
    /* (a control that changes its size under the pointer says where it will be: opts.rect, see kit.tooltip) */
    var a = anchor._dkTipRect ? anchor._dkTipRect() : anchor.getBoundingClientRect(), r = tipEl.getBoundingClientRect();
    var W = window.innerWidth, H = window.innerHeight;
    var x = clamp(a.left + a.width / 2 - 16, 8, W - 8 - r.width);
    var y = a.bottom + 6, above = false;
    if (y + r.height > H - 8) { y = a.top - 6 - r.height; above = true; }
    x = Math.round(x); y = Math.round(Math.max(8, y));
    tipEl.style.left = x + 'px';
    tipEl.style.top = y + 'px';
    /* it grows out of its control: origin on the edge that faces the control, under the control's middle */
    tipEl.style.transformOrigin = clamp(a.left + a.width / 2 - x, 0, r.width).toFixed(1) + 'px ' + (above ? '100%' : '0');
    tipEl.style.setProperty('--dk-dir', above ? '1' : '-1');
    if (animate && !warm) enter(tipEl);
  }
  /* natural end (pointer left, focus left, pressed): fades out, and the next tooltip stays warm */
  function hideTip() {
    clearTipTimer();
    if (!tipEl) return;
    var el = tipEl;
    tipEl = null; tipOwner = null;
    tipGone = clock();
    dropFading();
    if (motion.instant) { if (el.parentNode) el.parentNode.removeChild(el); return; }
    tipFading = el;
    leave(el, cssNum('--t-tip-out', 80));
  }
  /* Dismissed by the app (a drag starts, a section moves): gone, and the next one waits for its delay again. */
  kit.hideTooltip = function () { hideTip(); tipGone = -1e12; };
  /* No tooltips while something is being dragged (layout.js switches this on and off). */
  kit.pauseTooltips = function (on) { tipsPaused = !!on; if (tipsPaused) kit.hideTooltip(); };
  kit.tooltip = function (el, text, opts) {
    var delay = (opts && opts.delay) !== undefined ? opts.delay : 300;
    function over() {
      clearTipTimer();
      if (tipsPaused) return;
      if (tipWarm()) { showTip(el, el._dkTip, false); return; }
      tipTimer = after(delay, function () { tipTimer = null; showTip(el, el._dkTip, true); });
    }
    function out() { if (tipOwner === el || !tipEl) hideTip(); else clearTipTimer(); }
    el._dkTip = text;
    /* opts.rect: a function that returns the box the tooltip hangs under ({left, top, width, height, bottom}), for
     * a control that is drawn larger than its own box while the pointer is on it (a rail pill drops 25 px) */
    if (opts && typeof opts.rect === 'function') el._dkTipRect = opts.rect;
    el.addEventListener('pointerenter', over);
    el.addEventListener('pointerleave', out);
    el.addEventListener('pointerdown', out);
    /* keyboard focus only: a mouse click focuses a button too, and must not leave its tooltip standing */
    el.addEventListener('focus', function () {
      var byKeyboard = true;
      try { byKeyboard = el.matches(':focus-visible'); } catch (e) { byKeyboard = true; }
      if (byKeyboard) showTip(el, el._dkTip, false);
    });
    el.addEventListener('blur', out);
    el.setTooltip = function (t) { el._dkTip = t; };
    return el;
  };

  /* ------------------------------------------------------------------ toast
   * Rises --toast-rise and fades in (css/kit.css); leaves by fading. A toast that is already showing only changes
   * its text (stepping ticks sends one per click): it does not rise again. Centred on a whole pixel. */
  var toastEl = null, toastTimer = null, lastToast = '';
  kit.lastToast = function () { return lastToast; };       /* the status pill's tooltip names the last message */
  kit.toast = function (text, opts) {
    lastToast = String(text);
    var ms = (opts && opts.duration) || 1800;
    if (!toastEl) { toastEl = h('div', { 'class': 'dk-toast', role: 'status', 'aria-live': 'polite' }); layer('toast').appendChild(toastEl); }
    toastEl.textContent = text;
    toastEl.style.left = Math.round((window.innerWidth - toastEl.offsetWidth) / 2) + 'px';    /* also flushes the hidden style, so the first toast animates too */
    toastEl.classList.add('is-on');
    if (toastTimer) toastTimer.cancel();
    toastTimer = after(ms, function () { toastTimer = null; if (toastEl) toastEl.classList.remove('is-on'); });
    return toastEl;
  };

  /* ------------------------------------------------------------------ menu (Overlay / Dropdown list + list rows)
   * kit.openMenu({ items, anchor | x,y, width, minWidth, onSelect, onClose })
   * item: { label, value, icon (kit icon name -> 16 px glyph | image url | element), disabled, selected,
   *         checked (bool -> checkbox row), submenu: items | function() -> items, onSelect(item) }
   *       | { separator: true }
   * A list where any row has a glyph keeps a 16 px leading slot on every row, so the labels line up. */
  /* Motion (UX4): a list opened with the pointer grows out of the edge that touches its field (or out of the pointer
   * for a context menu) from opacity 0 and --pop-scale; opened from the keyboard (o.keyboard, or focusFirst, or the
   * last input was a key) it is simply there. It leaves by fading, faster, and takes no clicks while it fades. Rows
   * highlight at once. */
  var menuStack = null;
  function isGlyph(ic) { return typeof ic === 'string' && Object.prototype.hasOwnProperty.call(ICONS, ic); }
  /* a list's box as laid out (no transform: it may still be scaling in) */
  function menuBox(el) {
    var cs = getComputedStyle(el), l = parseFloat(el.style.left) || 0, t = parseFloat(el.style.top) || 0, w = parseFloat(cs.width), hh = parseFloat(cs.height);
    if (!isFinite(w) || !isFinite(hh)) { var r = el.getBoundingClientRect(); return r; }
    return { left: l, top: t, width: w, height: hh, right: l + w, bottom: t + hh };
  }
  kit.openMenu = function (o) {
    kit.closeMenus();
    hideTip();
    var levels = [];
    var api = { close: close, levels: levels, isOpen: function () { return menuStack === api; } };
    var byKey = o.keyboard !== undefined ? !!o.keyboard : (o.focusFirst ? true : lastInput === 'key');
    var tOut = cssNum('--t-pop-out', 90);
    menuStack = api;

    function close() {
      if (menuStack !== api) return;
      menuStack = null;
      levels.forEach(function (l) { leave(l.el, tOut); });
      levels.length = 0;
      document.removeEventListener('pointerdown', outside, true);
      document.removeEventListener('keydown', onKey, true);
      window.removeEventListener('blur', close);
      window.removeEventListener('resize', close);
      if (o.onClose) o.onClose();
    }
    function outside(e) {
      for (var i = 0; i < levels.length; i++) if (levels[i].el.contains(e.target)) return;
      if (o.anchor && o.anchor.contains(e.target)) return;
      /* Mark the press: it only closes the menu, so the thing under it must not also act on the click. */
      e.dkClosedMenu = true;
      close();
    }
    function trimTo(depth) {
      while (levels.length > depth + 1) { var l = levels.pop(); leave(l.el, tOut); }
    }
    function choose(level, i, viaKey) {
      if (menuStack !== api) return;                  /* a list that is leaving takes no clicks */
      var it = level.items[i];
      if (!it || it.disabled || it.separator) return;
      if (it.submenu) { openSub(level, i, true, !!viaKey); return; }
      close();
      if (it.onSelect) it.onSelect(it);
      if (o.onSelect) o.onSelect(it);
    }
    function setActive(level, i, viaPointer) {
      level.active = i;
      level.rows.forEach(function (r, j) { r.classList.toggle('is-active', j === i); });
      var it = level.items[i];
      if (viaPointer) {
        if (it && it.submenu && !it.disabled) openSub(level, i, false, false);
        else trimTo(level.depth);
      } else if (level.rows[i] && level.rows[i].scrollIntoView) {
        level.rows[i].scrollIntoView({ block: 'nearest' });
      }
    }
    function openSub(level, i, focusFirst, viaKey) {
      var cur = levels[level.depth + 1];
      if (cur && cur.from === i) {                    /* this row's submenu is open already: keep it, no second entrance */
        trimTo(level.depth + 1);
        if (focusFirst) setActive(cur, firstEnabled(cur, 0, 1), false);
        return;
      }
      trimTo(level.depth);
      var it = level.items[i];
      var items = typeof it.submenu === 'function' ? it.submenu() : it.submenu;
      var sub = build(items || [], level.depth + 1, { minWidth: 160 });
      sub.from = i;
      /* the parent may still be scaling in: use its laid-out box, not what is on screen this frame */
      var pm = menuBox(level.el), row = level.rows[i], r = sub.el.getBoundingClientRect();
      var rowTop = pm.top + level.el.clientTop + row.offsetTop - level.el.scrollTop;
      var x = pm.right + 4, y = rowTop - 5, left = false;
      if (x + r.width > window.innerWidth - 8) { x = pm.left - 4 - r.width; left = true; }
      var at = place(sub.el, x, y);
      /* it grows out of its row: origin on the edge that faces the parent list, at the row's height */
      sub.el.style.transformOrigin = (left ? '100% ' : '0 ') + clamp(rowTop + row.offsetHeight / 2 - at.y, 0, r.height).toFixed(1) + 'px';
      if (!viaKey) enter(sub.el);
      if (focusFirst) setActive(sub, firstEnabled(sub, 0, 1), false);
    }
    function firstEnabled(level, from, dir) {
      var n = level.items.length;
      for (var k = 0; k < n; k++) {
        var j = (from + k * dir + n * 4) % n;
        if (!level.items[j].disabled && !level.items[j].separator) return j;
      }
      return -1;
    }
    function onKey(e) {
      var level = levels[levels.length - 1];
      if (!level) return;
      var k = e.key, handled = true;
      if (k === 'ArrowDown') setActive(level, firstEnabled(level, level.active + 1, 1), false);
      else if (k === 'ArrowUp') setActive(level, firstEnabled(level, level.active < 0 ? level.items.length - 1 : level.active - 1, -1), false);
      else if (k === 'Home') setActive(level, firstEnabled(level, 0, 1), false);
      else if (k === 'End') setActive(level, firstEnabled(level, level.items.length - 1, -1), false);
      else if (k === 'Enter' || k === ' ') { if (level.active >= 0) choose(level, level.active, true); }
      else if (k === 'ArrowRight') { var it = level.items[level.active]; if (it && it.submenu && !it.disabled) openSub(level, level.active, true, true); }
      else if (k === 'ArrowLeft') { if (levels.length > 1) trimTo(levels.length - 2); else handled = false; }
      else if (k === 'Escape') { if (levels.length > 1) trimTo(levels.length - 2); else close(); }
      else if (k === 'Tab') { close(); handled = false; }
      else handled = false;
      if (handled) { e.preventDefault(); e.stopPropagation(); }
    }
    function build(items, depth, opts) {
      var el = h('div', { 'class': 'dk-menu', role: 'menu', tabindex: '-1' });
      if (opts.width) el.style.width = px(opts.width);
      else el.style.minWidth = px(opts.minWidth || 200);
      var level = { el: el, items: items, rows: [], depth: depth, active: -1 };
      var glyphs = items.some(function (it) { return isGlyph(it.icon); });
      items.forEach(function (it, i) {
        if (it.separator) {
          var sep = h('div', { 'class': 'dk-menu__sep', role: 'separator' });
          level.rows.push(sep);     /* keeps rows[] and items[] index-aligned; never active, never chosen */
          el.appendChild(sep);
          return;
        }
        var cls = 'dk-menu__row' + (it.selected ? ' is-selected' : '') + (it.disabled ? ' is-disabled' : '');
        var row = h('div', { 'class': cls, role: it.checked !== undefined ? 'menuitemcheckbox' : 'menuitem',
          'aria-disabled': it.disabled ? 'true' : null, 'aria-checked': it.checked !== undefined ? String(!!it.checked) : null,
          'aria-haspopup': it.submenu ? 'menu' : null });
        var box = it.checked !== undefined ? h('span', { 'class': 'dk-check__box' + (it.checked ? ' is-on' : '') }, icon('check')) : null;
        if (box) row.appendChild(glyphs ? h('span', { 'class': 'dk-menu__glyph' }, box) : box);
        if (isGlyph(it.icon)) row.appendChild(h('span', { 'class': 'dk-menu__glyph' }, icon(it.icon, { size: 16 })));
        else if (it.icon) row.appendChild(typeof it.icon === 'string' ? h('img', { 'class': 'dk-menu__icon', src: it.icon, alt: '' }) : it.icon);
        else if (glyphs && !box) row.appendChild(h('span', { 'class': 'dk-menu__glyph' }));
        row.appendChild(h('span', { 'class': 'dk-menu__label', text: it.label }));
        if (it.submenu) row.appendChild(h('span', { 'class': 'dk-menu__sub' }, icon('disclosure-collapsed')));
        row.addEventListener('pointerenter', function () { if (!it.disabled) setActive(level, i, true); else { trimTo(depth); level.rows.forEach(function (r) { r.classList.remove('is-active'); }); level.active = -1; } });
        row.addEventListener('click', function (e) { e.stopPropagation(); choose(level, i, e.detail === 0 && lastInput === 'key'); });
        level.rows.push(row);
        el.appendChild(row);
      });
      layer('menu').appendChild(el);
      levels.push(level);
      return level;
    }
    function place(el, x, y) {
      var r = el.getBoundingClientRect(), W = window.innerWidth, H = window.innerHeight;
      if (x + r.width > W - 8) x = W - 8 - r.width;
      if (y + r.height > H - 8) y = H - 8 - r.height;
      x = Math.round(Math.max(8, x)); y = Math.round(Math.max(8, y));
      el.style.left = x + 'px';
      el.style.top = y + 'px';
      return { x: x, y: y, w: r.width, h: r.height };
    }

    var root = build(o.items || [], 0, o), at;
    if (o.anchor) {
      var a = o.anchor.getBoundingClientRect(), r = root.el.getBoundingClientRect();
      var y = a.bottom + 4, above = false;
      if (y + r.height > window.innerHeight - 8 && a.top - 4 - r.height >= 8) { y = a.top - 4 - r.height; above = true; }
      at = place(root.el, a.left, y);
      /* origin: the edge that touches the field, under the field's middle */
      root.el.style.transformOrigin = clamp(a.left + a.width / 2 - at.x, 0, at.w).toFixed(1) + 'px ' + (above ? '100%' : '0');
    } else {
      at = place(root.el, num(o.x, 0), num(o.y, 0));
      /* origin: the pointer (inside the list's box, also when the list was pushed back on screen) */
      root.el.style.transformOrigin = clamp(num(o.x, 0) - at.x, 0, at.w).toFixed(1) + 'px ' + clamp(num(o.y, 0) - at.y, 0, at.h).toFixed(1) + 'px';
    }
    if (!byKey) enter(root.el);
    var sel = -1;
    root.items.forEach(function (it, i) { if (it.selected && sel < 0) sel = i; });
    if (sel >= 0) setActive(root, sel, false);
    else if (o.focusFirst) setActive(root, firstEnabled(root, 0, 1), false);
    document.addEventListener('pointerdown', outside, true);
    document.addEventListener('keydown', onKey, true);
    window.addEventListener('blur', close);
    window.addEventListener('resize', close);
    try { root.el.focus({ preventScroll: true }); } catch (e) { /* older engines */ }
    return api;
  };
  kit.closeMenus = function () { if (menuStack) menuStack.close(); };
  kit.isMenuOpen = function () { return !!menuStack; };

  /* ------------------------------------------------------------------ button (Overlay / Button: Type, State, Shortcut, Size) */
  kit.button = function (o) {
    o = o || {};
    var type = o.type || 'secondary', size = o.size === 32 ? 32 : 34;
    var b = h('button', { type: 'button', 'class': 'dk-btn dk-btn--' + type + ' dk-btn--' + size + (o.shortcut ? ' dk-btn--shortcut' : '') + (o.fill ? ' dk-btn--fill' : '') });
    var main = h('span', { 'class': 'dk-btn__main' });
    var iconSlot = null;
    if (o.icon) { iconSlot = typeof o.icon === 'string' ? icon(o.icon) : o.icon; main.appendChild(iconSlot); }
    var label = h('span', { 'class': 'dk-btn__label', text: o.label || '' });
    main.appendChild(label);
    b.appendChild(main);
    var sc = null;
    if (o.shortcut) { sc = h('span', { 'class': 'dk-btn__shortcut dk-tnum', text: o.shortcut }); b.appendChild(sc); }
    sizeTo(b, o.width);
    if (o.title) b.setAttribute('aria-label', o.title);
    b.disabled = !!o.disabled;
    b.addEventListener('click', function (e) { if (!b.disabled && o.onClick) o.onClick(e); });
    b.setLabel = function (t) { label.textContent = t; };
    b.setShortcut = function (t) { if (sc) sc.textContent = t; };
    b.setDisabled = function (d) { b.disabled = !!d; };
    return b;
  };

  /* Overlay / Toolbar button (Tone = default | danger | muted | quiet | filled) - icon + label rows such as
   * Reset path, Seek, Replace, Delete, Clear all... */
  kit.toolbarButton = function (o) {
    o = o || {};
    var tone = o.tone || 'default';
    var b = h('button', { type: 'button', 'class': 'dk-tbtn dk-tbtn--' + tone });
    if (o.icon) b.appendChild(typeof o.icon === 'string' ? icon(o.icon, { size: 16 }) : o.icon);
    var label = h('span', { 'class': 'dk-tbtn__label', text: o.label || '' });
    if (o.label) b.appendChild(label);
    sizeTo(b, o.width);
    b.disabled = !!o.disabled;
    b.addEventListener('click', function (e) { if (!b.disabled && o.onClick) o.onClick(e); });
    b.setLabel = function (t) { label.textContent = t; };
    b.setDisabled = function (d) { b.disabled = !!d; };
    return b;
  };

  /* Overlay / Icon button (28 x 28, 16 px glyph) - Undo / Redo in a panel header. */
  kit.iconButton = function (o) {
    o = o || {};
    var b = h('button', { type: 'button', 'class': 'dk-ibtn', 'aria-label': o.title || o.icon || '' }, icon(o.icon, { size: 16 }));
    b.disabled = !!o.disabled;
    if (o.title) kit.tooltip(b, o.title);
    b.addEventListener('click', function (e) { if (!b.disabled && o.onClick) o.onClick(e); });
    b.setDisabled = function (d) { b.disabled = !!d; };
    return b;
  };

  /* Overlay / Chevron button (Dir, State, Size) */
  kit.chevronButton = function (o) {
    o = o || {};
    var dir = o.dir === 'right' || o.dir === 'next' ? 'right' : 'left';
    var b = h('button', { type: 'button', 'class': 'dk-chev dk-chev--' + (o.size === 32 ? 32 : 34) + (o.tone === 'field' ? ' dk-chev--field' : ''),
      'aria-label': o.title || (dir === 'left' ? 'Previous' : 'Next') }, icon('chevron-' + dir));
    b.disabled = !!o.disabled;
    b.addEventListener('click', function (e) { if (!b.disabled && o.onClick) o.onClick(e); });
    b.setDisabled = function (d) { b.disabled = !!d; };
    return b;
  };

  /* Overlay / Shortcut chip */
  kit.shortcutChip = function (o) {
    o = typeof o === 'string' ? { keys: o } : (o || {});
    var c = h('span', { 'class': 'dk-chip dk-chip--' + (o.size === 32 ? 32 : 34), text: o.keys || '' });
    sizeTo(c, o.width);
    c.setKeys = function (t) { c.textContent = t; };
    return c;
  };

  /* ------------------------------------------------------------------ dropdown (Overlay / Dropdown, Size 34) */
  function normOptions(list) {
    return (list || []).map(function (op) {
      if (op !== null && typeof op === 'object') return { value: op.value !== undefined ? op.value : op.label, label: op.label !== undefined ? String(op.label) : String(op.value), icon: op.icon, disabled: !!op.disabled };
      return { value: op, label: String(op) };
    });
  }
  function leadNode(ic) {
    if (!ic) return null;
    if (typeof ic === 'string') return h('img', { 'class': 'dk-dd__icon', src: ic, alt: '' });
    return ic.cloneNode ? ic.cloneNode(true) : null;
  }
  kit.dropdown = function (o) {
    o = o || {};
    var options = normOptions(o.options);
    var value = o.value !== undefined ? o.value : (options[0] ? options[0].value : undefined);
    var el = h('button', { type: 'button', 'class': 'dk-dd' + (o.size === 32 ? ' dk-dd--32' : ''), 'aria-haspopup': 'listbox', 'aria-expanded': 'false' });
    if (o.title) el.setAttribute('aria-label', o.title);
    var main = h('span', { 'class': 'dk-dd__main' });
    var lead = h('span', { 'class': 'dk-dd__lead' });
    var val = h('span', { 'class': 'dk-dd__value' });
    main.appendChild(lead); main.appendChild(val);
    el.appendChild(main);
    el.appendChild(h('span', { 'class': 'dk-dd__chev' }, icon('dropdown-chevron')));
    sizeTo(el, o.width);
    el.disabled = !!o.disabled;
    var menu = null;

    function find(v) { for (var i = 0; i < options.length; i++) if (options[i].value === v) return options[i]; return null; }
    function indexOf(v) { for (var i = 0; i < options.length; i++) if (options[i].value === v) return i; return -1; }
    function render() {
      var op = find(value);
      val.textContent = op ? op.label : (o.placeholder || '');
      lead.textContent = '';
      var ic = (op && op.icon) || o.leadingIcon;
      var node = leadNode(typeof ic === 'function' ? ic(op) : ic);
      if (node) lead.appendChild(node);
      lead.style.display = node ? '' : 'none';
    }
    function set(v, fire) {
      value = v; render();
      if (fire && o.onChange) o.onChange(v, find(v));
    }
    function open(viaKey) {
      if (el.disabled || menu) return;
      el.classList.add('is-open');
      el.setAttribute('aria-expanded', 'true');
      menu = kit.openMenu({
        anchor: el,
        width: Math.max(el.getBoundingClientRect().width, num(o.menuWidth, 292)),
        items: options.map(function (op) { return { label: op.label, value: op.value, icon: op.icon, disabled: op.disabled, selected: op.value === value }; }),
        focusFirst: true,
        keyboard: !!viaKey,
        onSelect: function (it) { if (it.value !== value) set(it.value, true); },
        onClose: function () { menu = null; el.classList.remove('is-open'); el.setAttribute('aria-expanded', 'false'); }
      });
    }
    /* The field has no pressed state, so the answer to a press is the list itself: with a mouse it opens (or
     * closes) on pointer-down, in the same frame, and the click that follows is spent. Keyboard, touch and pen act
     * on the click. */
    var spent = false;
    el.addEventListener('pointerdown', function (e) {
      spent = false;
      if (e.button !== 0 || e.pointerType !== 'mouse' || el.disabled) return;
      spent = true;
      if (menu) menu.close(); else open(false);
    });
    el.addEventListener('click', function (e) {
      if (spent && e.detail !== 0) { spent = false; return; }
      spent = false;
      if (menu) menu.close(); else open(e.detail === 0);
    });
    el.addEventListener('keydown', function (e) {
      if (menu) return;
      if (e.key === 'ArrowDown' || e.key === 'ArrowUp' || e.key === 'Enter' || e.key === ' ') { e.preventDefault(); open(true); }
    });
    el.getValue = function () { return value; };
    el.getOption = function () { return find(value); };
    el.setValue = function (v) { set(v, false); };
    el.setOptions = function (list, v) { options = normOptions(list); if (v !== undefined) value = v; else if (!find(value) && options[0]) value = options[0].value; render(); };
    el.getOptions = function () { return options.slice(); };
    el.setDisabled = function (d) { el.disabled = !!d; if (d && menu) menu.close(); };
    el.open = function () { open(true); };            /* opened by code: simply there */
    el.close = function () { if (menu) menu.close(); };
    /* Cycle (used by steppers): dir -1 / +1, returns true when the value changed. */
    el.step = function (dir, wrap) {
      var i = indexOf(value), n = options.length;
      if (!n) return false;
      var j = i + dir;
      while (j >= 0 && j < n && options[j].disabled) j += dir;
      if (j < 0 || j >= n) { if (!wrap) return false; j = (j + n) % n; }
      if (options[j].value === value) return false;
      set(options[j].value, true);
      return true;
    };
    el.canStep = function (dir) { var i = indexOf(value) + dir; return i >= 0 && i < options.length; };
    render();
    return el;
  };

  /* Stepper: [dropdown] 8 [<] 8 [>] - cycling through options (rule: steppers next to the dropdown they change). */
  kit.stepper = function (o) {
    o = o || {};
    var wrap = !!o.wrap;
    var dd = kit.dropdown({ options: o.options, value: o.value, width: o.width, onChange: function (v, op) { sync(); if (o.onChange) o.onChange(v, op); }, title: o.title });
    var prev = kit.chevronButton({ dir: 'left', onClick: function () { dd.step(-1, wrap); sync(); } });
    var next = kit.chevronButton({ dir: 'right', onClick: function () { dd.step(1, wrap); sync(); } });
    var el = h('div', { 'class': 'dk-stepper' }, [dd, h('span', { 'class': 'dk-stepper__chevs' }, [prev, next])]);
    var disabled = !!o.disabled;
    function sync() {
      dd.setDisabled(disabled);
      prev.setDisabled(disabled || (!wrap && !dd.canStep(-1)));
      next.setDisabled(disabled || (!wrap && !dd.canStep(1)));
    }
    el.dropdown = dd;
    el.getValue = dd.getValue;
    el.setValue = function (v) { dd.setValue(v); sync(); };
    el.setOptions = function (l, v) { dd.setOptions(l, v); sync(); };
    el.setDisabled = function (d) { disabled = !!d; sync(); };
    sync();
    return el;
  };

  /* Joined field: one box that holds a value (a dropdown or a text), a divider, then [<] [>] together: the Replay bar's
   * player and camera pickers, which are the standard (Kara 12-18 "Bar is the standard"; the arrows-at-both-ends look of
   * the morning of 12-18 is gone).
   *   kit.joined({ control: kit.dropdown(...) | text: 'View', dim: '2/5', width | fill: true, onPrev, onNext, titles: ['Previous target', 'Next target'] })
   * With a dropdown and no onPrev / onNext the arrows step through its options (wrap: true goes round).
   * Methods: setText(text, dim), setPrevDisabled(b), setNextDisabled(b), sync(); .dropdown, .prevButton, .nextButton */
  kit.joined = function (o) {
    o = o || {};
    var dd = o.control || null, t = o.titles || [];
    var prev = kit.chevronButton({ dir: 'left', title: t[0], onClick: function () { if (o.onPrev) o.onPrev(); else if (dd && dd.step) { dd.step(-1, o.wrap !== false); } sync(); } });
    var next = kit.chevronButton({ dir: 'right', title: t[1], onClick: function () { if (o.onNext) o.onNext(); else if (dd && dd.step) { dd.step(1, o.wrap !== false); } sync(); } });
    var b = h('b', { text: o.dim || '' }), tx = h('span', { text: o.text || '' });
    var main = h('span', { 'class': 'dk-joined__main' }, dd ? [dd] : [h('span', { 'class': 'dk-joined__text dk-tnum' }, [tx, ' ', b])]);
    var el = h('div', { 'class': 'dk-joined' + (o.fill ? ' dk-joined--fill' : '') }, [main, h('span', { 'class': 'dk-joined__vr', 'aria-hidden': 'true' }), prev, next]);
    if (o.width) el.style.width = px(o.width);
    function sync() {
      if (!dd || o.onPrev || o.onNext || o.wrap !== false) return;
      prev.setDisabled(!dd.canStep(-1)); next.setDisabled(!dd.canStep(1));
    }
    el.dropdown = dd; el.prevButton = prev; el.nextButton = next; el.sync = sync;
    el.setText = function (a, c) { tx.textContent = a; b.textContent = c || ''; };
    el.setPrevDisabled = function (d) { prev.setDisabled(d); };
    el.setNextDisabled = function (d) { next.setDisabled(d); };
    sync();
    return el;
  };

  /* Pager: [<] 10 text 10 [>] - "View 2/5", "1-4 of 4". */
  kit.pager = function (o) {
    o = o || {};
    var prev = kit.chevronButton({ dir: 'left', size: o.size, onClick: function () { if (o.onPrev) o.onPrev(); } });
    var next = kit.chevronButton({ dir: 'right', size: o.size, onClick: function () { if (o.onNext) o.onNext(); } });
    var text = h('span', { 'class': 'dk-pager__text dk-tnum', text: o.text || '' });
    var el = h('div', { 'class': 'dk-pager' }, [prev, text, next]);
    if (o.gap !== undefined) el.style.gap = px(o.gap);
    el.setText = function (t) { text.textContent = t; };
    el.setPrevDisabled = function (d) { prev.setDisabled(d); };
    el.setNextDisabled = function (d) { next.setDisabled(d); };
    el.prevButton = prev; el.nextButton = next;
    return el;
  };

  /* ------------------------------------------------------------------ segmented (container + Overlay / Segment) */
  /* Motion (UX4): at rest the selected segment paints its own fill (the Figma frame, to the pixel). When the
   * selection changes by pointer (on pointer-down, in the same frame) or by setValue, one element, the thumb, carries
   * the fill from the old segment to the new one on the `thumb` spring, and because the selected segment is wider,
   * every label rides to its new place on the same spring (FLIP: the layout changes at once, transforms run down to
   * zero). A change mid-way continues from what is on screen, with its velocity. Arrow keys: it jumps. */
  kit.segmented = function (o) {
    o = o || {};
    var options = normOptions(o.options);
    var value = o.value !== undefined ? o.value : (options[0] && options[0].value);
    var el = h('div', { 'class': 'dk-seg', role: 'radiogroup' });
    if (o.title) el.setAttribute('aria-label', o.title);
    sizeTo(el, o.width);
    var items = options.map(function (op) {
      var b = h('button', { type: 'button', 'class': 'dk-seg__item', role: 'radio', text: op.label });
      /* mouse: the press selects, at once (a segment has no pressed look; the selection is the answer) */
      b.addEventListener('pointerdown', function (e) {
        if (e.button !== 0 || e.pointerType !== 'mouse' || b.disabled || el.classList.contains('is-disabled')) return;
        set(op.value, true, true);
      });
      /* keyboard (detail 0): jumps. Touch and pen select here, with the glide. After a mouse press this is a no-op. */
      b.addEventListener('click', function (e) { if (!el.classList.contains('is-disabled')) set(op.value, true, e.detail !== 0); });
      el.appendChild(b);
      return b;
    });
    var thumb = h('span', { 'class': 'dk-seg__thumb', 'aria-hidden': 'true' });
    el.appendChild(thumb);                                    /* last: el.children[i] stays the i-th segment */
    el.addEventListener('keydown', function (e) {
      if (e.key !== 'ArrowLeft' && e.key !== 'ArrowRight') return;
      var i = indexOf(value);
      if (i < 0) i = 0;
      var j = clamp(i + (e.key === 'ArrowRight' ? 1 : -1), 0, options.length - 1);
      if (j !== i) { set(options[j].value, true, false); items[j].focus(); }
      e.preventDefault();
    });
    function indexOf(v) { for (var i = 0; i < options.length; i++) if (options[i].value === v) return i; return -1; }
    function render() {
      options.forEach(function (op, i) {
        var on = op.value === value;
        items[i].classList.toggle('is-selected', on);
        items[i].setAttribute('aria-checked', String(on));
        items[i].tabIndex = on ? 0 : -1;
      });
    }

    /* ---- the glide. Springs hold offsets from the resting layout in px: 0 = at rest. */
    var gliding = false, starting = false, thumbSpring = null, labelSprings = null;
    var thumbBase = 0, thumbMin = 0, thumbMax = 0;
    /* each segment's box as laid out now, in the container's padding box (a running glide's own offsets taken off) */
    function boxes() {
      var er = el.getBoundingClientRect(), x0 = er.left + el.clientLeft;
      return items.map(function (b, k) {
        var r = b.getBoundingClientRect(), d = gliding ? labelSprings[k].x : 0;
        return { left: r.left - x0 - d, width: r.width };
      });
    }
    function paintThumb(x) { thumb.style.transform = 'translate3d(' + clamp(thumbBase + x, thumbMin, thumbMax).toFixed(2) + 'px,0,0)'; }
    function paintLabel(k, x) { items[k].style.transform = x ? 'translate3d(' + x.toFixed(2) + 'px,0,0)' : ''; }
    function endGlide() {
      if (!gliding || starting) return;
      if (!thumbSpring.done) return;
      for (var k = 0; k < labelSprings.length; k++) if (!labelSprings[k].done) return;
      gliding = false;
      el.classList.remove('is-gliding');
      thumb.style.transform = ''; thumb.style.width = ''; tidy(thumb);
      items.forEach(function (b) { b.style.transform = ''; tidy(b); });
    }
    function stopGlide() {
      if (!gliding) return;
      thumbSpring.jump(0);
      labelSprings.forEach(function (s) { s.jump(0); });
      endGlide();
    }
    function set(v, fire, glide) {
      var changed = v !== value, from = indexOf(value), to = indexOf(v);
      var move = changed && glide && !noMove() && from >= 0 && to >= 0 && el.offsetWidth > 0;
      var shown = null;
      if (move) {
        /* what is on screen now: where the fill is and where every label's middle is */
        var b0 = boxes();
        shown = { thumb: b0[from].left + (gliding ? thumbSpring.x : 0), mids: b0.map(function (r, k) { return r.left + r.width / 2 + (gliding ? labelSprings[k].x : 0); }) };
      }
      value = v; render();
      if (move) {
        if (!thumbSpring) {
          thumbSpring = motion.spring({ token: 'thumb', kind: 'px', value: 0, render: paintThumb, onRest: endGlide });
          labelSprings = items.map(function (b, k) {
            return motion.spring({ token: 'thumb', kind: 'px', value: 0, render: function (x) { paintLabel(k, x); }, onRest: endGlide });
          });
        }
        var b1 = boxes(), n = b1.length;                   /* the new layout (the old offsets are still on: boxes() takes them off) */
        thumbBase = b1[to].left;
        thumbMin = b1[0].left;                              /* walls: the fill never leaves the track */
        thumbMax = b1[n - 1].left + b1[n - 1].width - b1[to].width;
        thumb.style.width = b1[to].width + 'px';
        gliding = true; starting = true;
        el.classList.add('is-gliding');
        thumbSpring.set(0, { from: shown.thumb - thumbBase, token: 'thumb' });
        labelSprings.forEach(function (s, k) { s.set(0, { from: shown.mids[k] - (b1[k].left + b1[k].width / 2), token: 'thumb' }); });
        starting = false;
        paintThumb(thumbSpring.x);
        endGlide();                                         /* nothing to travel (all offsets under the rest threshold) */
      } else if (changed) stopGlide();
      if (fire && changed && o.onChange) o.onChange(v);
    }
    el.getValue = function () { return value; };
    el.springs = function () { return thumbSpring ? { thumb: thumbSpring, 'first label': labelSprings[0] } : {}; };     /* for film traces */
    el.setValue = function (v) { set(v, false, true); };      /* set by something else: you see it travel */
    el.setDisabled = function (d) { el.classList.toggle('is-disabled', !!d); items.forEach(function (b) { b.disabled = !!d; }); };
    render();
    return el;
  };

  /* ------------------------------------------------------------------ checkbox (Overlay / Checkbox, optional Info icon after it) */
  kit.checkbox = function (o) {
    o = o || {};
    var checked = !!o.checked, disabled = !!o.disabled;
    var box = h('span', { 'class': 'dk-check__box' }, icon('check'));
    var label = h('span', { 'class': 'dk-check__label', text: o.label || '' });
    var c = h('span', { 'class': 'dk-check', role: 'checkbox', tabindex: '0' }, [box, o.label ? label : null]);
    function render() {
      c.classList.toggle('is-checked', checked);
      c.classList.toggle('is-disabled', disabled);
      box.classList.toggle('is-on', checked);
      c.setAttribute('aria-checked', String(checked));
      c.setAttribute('aria-disabled', String(disabled));
      c.tabIndex = disabled ? -1 : 0;
    }
    /* Motion (UX4): colour and the check mark's opacity are CSS (css/kit.css). After a pointer click the mark also
     * pops in on the `pop` spring (the one small bounce in the kit: a confirmation). Keys and setValue: no pop. */
    var mark = box.firstChild, pop = null;
    function toggle(byPointer) {
      if (disabled) return;
      checked = !checked; render();
      if (checked && byPointer && !noMove()) {
        if (!pop) pop = motion.spring({ token: 'pop', kind: 'scale', value: 1, render: function (x) { mark.style.transform = x === 1 ? '' : 'scale(' + x.toFixed(4) + ')'; if (x === 1) tidy(mark); } });
        pop.set(1, { from: cssNum('--check-pop-from', 0.5), v: 0, token: 'pop' });
      } else if (pop) pop.jump(1);
      if (o.onChange) o.onChange(checked);
    }
    c.addEventListener('click', function (e) { toggle(e.detail !== 0); });
    c.addEventListener('keydown', function (e) { if (e.key === ' ' || e.key === 'Enter') { e.preventDefault(); toggle(false); } });
    var el = c;
    if (o.info) {
      el = h('span', { 'class': 'dk-checkrow' }, [c, kit.infoIcon(o.info)]);
      el.box = c;
    }
    el.getValue = function () { return checked; };
    el.springs = function () { return pop ? { pop: pop } : {}; };       /* for film traces */
    el.isChecked = el.getValue;
    el.setValue = function (v) { checked = !!v; render(); };
    el.setChecked = el.setValue;
    el.setDisabled = function (d) { disabled = !!d; render(); };
    el.setLabel = function (t) { label.textContent = t; };
    render();
    return el;
  };

  /* ------------------------------------------------------------------ slider (Overlay / Slider line, Free camera stacked row)
   * slider({ label, min, max, step, value, default, format, unit, map: 'linear'|'log'|'log1p',
   *          layout: 'inline'|'stacked', labelWidth: 74, trackWidth: 238|'fill', snapStep, disabled,
   *          onChange(value, phase) })  phase: 'drag' | 'end' | 'type' | 'reset' | 'key'
   * Drag on track or thumb (the thumb follows the pointer), Ctrl = fine 0.1x, Shift = fast 2.5x, Alt snaps
   * to clean steps, a modifier change mid-drag re-anchors (no jump), right-click resets to default,
   * click the value to type (Enter / Esc), arrow keys step. */
  kit.slider = function (o) {
    o = o || {};
    var min = num(o.min, 0), max = num(o.max, 1), step = num(o.step, 0);
    var map = o.map || 'linear';
    var def = o.default;
    var disabled = !!o.disabled;
    var stacked = o.layout === 'stacked';
    var fmt = formatter(o.format, step || (max - min) / 100, o.unit);
    var snapStep = num(o.snapStep, step ? step * 10 : niceStep(max - min));
    function clampV(v) { return clamp(v, min, max); }
    var value = clampV(num(o.value, def !== undefined ? def : min));

    function toT(v) {
      if (max === min) return 0;
      if (map === 'log' && min > 0) return Math.log(v / min) / Math.log(max / min);
      if (map === 'log1p') return Math.log(1 + v - min) / Math.log(1 + max - min);
      return (v - min) / (max - min);
    }
    function fromT(t) {
      t = clamp(t, 0, 1);
      if (map === 'log' && min > 0) return min * Math.pow(max / min, t);
      if (map === 'log1p') return min + Math.pow(1 + max - min, t) - 1;
      return min + t * (max - min);
    }

    var el = h('div', { 'class': 'dk-slider' + (stacked ? ' dk-slider--stacked' : '') });
    var label = h('span', { 'class': 'dk-slider__label', text: o.label || '' });
    var fill = h('span', { 'class': 'dk-slider__fill' });
    var thumb = h('span', { 'class': 'dk-slider__thumb' });
    var trk = h('div', { 'class': 'dk-slider__track', role: 'slider', tabindex: '0', 'aria-label': o.label || '', 'aria-valuemin': String(min), 'aria-valuemax': String(max) }, [fill, thumb]);
    var val = h('span', { 'class': 'dk-slider__value dk-tnum' });
    var head = null;
    if (stacked) {
      head = h('div', { 'class': 'dk-slider__head' }, [label, val]);
      el.appendChild(head); el.appendChild(trk);
    } else {
      label.style.width = px(num(o.labelWidth, 74));
      var tw = o.trackWidth === undefined ? 238 : o.trackWidth;
      if (tw === 'fill') { trk.style.flex = '1 1 auto'; trk.style.marginRight = px(num(o.valueGap, 16)); }
      else trk.style.width = px(tw);
      el.appendChild(label); el.appendChild(trk); el.appendChild(val);
    }

    function render() {
      var t = clamp(toT(value), 0, 1);
      thumb.style.left = 'calc((100% - 12px) * ' + t + ')';
      fill.style.width = 'calc((100% - 12px) * ' + t + ' + 6px)';
      val.textContent = fmt(value);
      trk.setAttribute('aria-valuenow', String(value));
      trk.setAttribute('aria-valuetext', fmt(value));
      el.classList.toggle('is-disabled', disabled);
      trk.tabIndex = disabled ? -1 : 0;
    }
    function emit(phase) { if (o.onChange) o.onChange(value, phase); }

    /* Motion (UX4). Under the hand (drag, keys, typing) the thumb is where the value is, at once. When something
     * else sets the value (setValue, setRange, reset: a Reset or Snap button, a preset) the layout lands at once and
     * the thumb and the fill glide there on the `value` spring, by transform only. The spring holds the thumb's
     * offset from its resting place in px (0 = at rest); a new value mid-way continues from what is on screen.
     * UX5: a press on the track away from the thumb is such a set too. The value is the pointer's at once (text,
     * aria, onChange), and the thumb glides to the pointer from where it was drawn instead of jumping there. If the
     * hand drags on before it has arrived, the value follows the hand 1:1 and what is left of the way runs out on
     * top of it (`carried`): the thumb catches the hand, it never waits for it. A press on the thumb itself (6 px)
     * is under the hand as before, and so is a press with Ctrl or Shift (it does not set the value). */
    var glide = null, glideW = 0, glideAt = 0, carried = false;
    function trackW() { return Math.max(0, trk.offsetWidth - 12); }
    function shownT() { var t = clamp(toT(value), 0, 1), w = trackW(); return glide && !glide.done && w ? t + glide.x / w : t; }
    function paintGlide(x) {
      if (!glideW) return;
      x = clamp(x, -glideAt, glideW - glideAt);               /* walls: the thumb never leaves the track */
      var fillW = glideAt + 6;                                /* the fill ends under the thumb's middle */
      thumb.style.transform = 'translate3d(' + x.toFixed(2) + 'px,0,0)';
      fill.style.setProperty('--dk-fill', ((fillW - 2 + x) / (fillW - 2)).toFixed(4));
    }
    function endGlide() {
      carried = false;
      el.classList.remove('is-gliding');
      thumb.style.transform = '';
      fill.style.removeProperty('--dk-fill');
    }
    function stopGlide() { if (glide && !glide.done) glide.jump(0); }
    /* t0 = the place (0..1) the thumb was drawn at before the change */
    function glideFrom(t0) {
      var w = trackW(), t1 = clamp(toT(value), 0, 1);
      carried = false;
      if (!w || noMove() || el.classList.contains('is-dragging') || Math.abs(t0 - t1) * w < 0.5) { stopGlide(); return; }
      if (!glide) glide = motion.spring({ token: 'value', kind: 'px', value: 0, render: paintGlide, onRest: endGlide });
      glideW = w; glideAt = t1 * w;
      el.classList.add('is-gliding');
      glide.set(0, { from: (t0 - t1) * w, token: 'value' });
    }
    function setValue(v, phase, altKey) {
      v = altKey ? quantize(v, snapStep) : quantize(v, step);
      v = clampV(v);
      if (v === value) return false;
      if (carried && glide && !glide.done && phase === 'drag') {
        value = v; render();                                  /* the hand moves on while the press still glides: */
        glideAt = clamp(toT(value), 0, 1) * glideW;           /* the rest of the way rides on the new place */
        paintGlide(glide.x);
      } else {
        stopGlide();                                          /* the hand has it now */
        value = v; render();
      }
      if (phase) emit(phase);
      return true;
    }
    /* a press on the track at t (0..1), away from the thumb: the value at once, the thumb on the spring */
    function pressTo(t, altKey) {
      var t0 = shownT(), v = clampV(altKey ? quantize(fromT(t), snapStep) : quantize(fromT(t), step)), changed = v !== value;
      value = v; render();
      glideFrom(t0);
      carried = !!glide && !glide.done;
      if (changed) emit('drag');
    }

    trk.addEventListener('pointerdown', function (e) {
      if (disabled || e.button !== 0) return;
      e.preventDefault();
      try { trk.focus({ preventScroll: true }); } catch (err) { /* ignore */ }
      var rect = trk.getBoundingClientRect();
      var w = Math.max(1, rect.width - 12);
      var mods = modsOf(e);
      var anchorX = e.clientX, anchorT;
      if (!mods.fine && !mods.fast) {
        anchorT = clamp((e.clientX - rect.left - 6) / w, 0, 1);
        if (Math.abs(anchorT - shownT()) * w > 6) pressTo(anchorT, mods.alt);       /* away from the thumb: it glides there */
        else setValue(fromT(anchorT), 'drag', mods.alt);                            /* on the thumb: under the hand */
      } else { stopGlide(); anchorT = toT(value); }
      el.classList.add('is-dragging');
      track(function (ev) {
        var m = modsOf(ev);
        if (m.key !== mods.key) { anchorX = ev.clientX; anchorT = toT(value); mods = m; }
        var f = mods.fine ? 0.1 : mods.fast ? 2.5 : 1;
        setValue(fromT(anchorT + (ev.clientX - anchorX) / w * f), 'drag', mods.alt);
      }, function () { el.classList.remove('is-dragging'); carried = false; emit('end'); });       /* let go: a glide that still runs runs out */
    });
    /* (A press while the thumb is still gliding, from a Reset or from an earlier press: it goes on from where it is
     * drawn, with the speed it has. Until UX5 the glide was ended first and the thumb jumped.) */
    function resetTo() {
      var v = clampV(def), t0;
      if (v === value) return false;
      t0 = shownT();
      value = v; render();
      glideFrom(t0);
      emit('reset');
      return true;
    }
    function reset(e) {
      e.preventDefault(); e.stopPropagation();
      if (disabled || def === undefined) return;
      resetTo();
    }
    trk.addEventListener('contextmenu', reset);
    val.addEventListener('contextmenu', reset);
    trk.addEventListener('keydown', function (e) {
      if (disabled) return;
      var d = step || (max - min) / 100, k = e.key, mult = e.shiftKey ? 10 : e.ctrlKey ? 0.1 : 1;
      var v = null;
      if (k === 'ArrowRight' || k === 'ArrowUp') v = value + d * mult;
      else if (k === 'ArrowLeft' || k === 'ArrowDown') v = value - d * mult;
      else if (k === 'Home') v = min;
      else if (k === 'End') v = max;
      else if (k === 'Enter') { e.preventDefault(); openEntry(); return; }
      if (v === null) return;
      e.preventDefault();
      setValue(v, 'key');
    });

    /* Typing (Readout = Typing): the number entry opens over the slider (inline) or over the value (stacked). */
    var entry = null;
    function openEntry() {
      if (disabled || entry) return;
      entry = h('input', { 'class': 'dk-entry dk-tnum', type: 'text', spellcheck: 'false', 'aria-label': o.label || 'Value' });
      entry.value = fmt.bare(value);
      if (stacked) { entry.classList.add('dk-entry--stacked'); head.appendChild(entry); }
      else { entry.style.left = px(num(o.labelWidth, 74)); el.appendChild(entry); }
      el.classList.add('is-typing');
      entry.focus();
      entry.select();
      entry.addEventListener('keydown', function (e) {
        e.stopPropagation();
        if (e.key === 'Enter') { e.preventDefault(); commit(); }
        else if (e.key === 'Escape') { e.preventDefault(); closeEntry(); }
      });
      entry.addEventListener('blur', commit);
      entry.addEventListener('pointerdown', function (e) { e.stopPropagation(); });
    }
    function closeEntry() {
      if (!entry) return;
      var en = entry; entry = null;
      el.classList.remove('is-typing');
      if (en.parentNode) en.parentNode.removeChild(en);
    }
    function commit() {
      if (!entry) return;
      var v = parseNum(entry.value);
      closeEntry();
      if (isFinite(v)) setValue(v, 'type');
    }
    val.addEventListener('click', openEntry);

    el.getValue = function () { return value; };
    el.springs = function () { return glide ? { glide: glide } : {}; };     /* for film traces */
    el.setValue = function (v) {
      v = clampV(num(v, value));
      if (v === value) { render(); return; }
      var t0 = shownT();
      value = v; render();
      glideFrom(t0);
    };
    el.setDisabled = function (d) { disabled = !!d; render(); };
    el.setLabel = function (t) { label.textContent = t; trk.setAttribute('aria-label', t); };
    el.setRange = function (a, b) { var t0 = shownT(); min = a; max = b; value = clampV(value); render(); glideFrom(t0); };
    el.reset = function () { if (def !== undefined) { if (!resetTo()) { render(); emit('reset'); } } };
    el.openEntry = openEntry;
    el.track = trk;
    el.valueEl = val;
    render();
    return el;
  };

  /* ------------------------------------------------------------------ number field (Overlay / Drag field, Size 34)
   * numberField({ value, step: value per pixel (default 0.1), min, max, default, format, unit, width: 64,
   *               disabled, onChange(value, phase) })
   * Drag left / right to scrub (Ctrl 0.1x, Shift 10x, Alt snaps), click to type (Enter / Esc), right-click resets. */
  kit.numberField = function (o) {
    o = o || {};
    var speed = num(o.step, 0.1), min = num(o.min, -Infinity), max = num(o.max, Infinity), def = o.default;
    var precision = num(o.precision, decimalsOf(speed));
    var fmt = formatter(o.format !== undefined ? o.format : precision, speed, o.unit);
    var disabled = !!o.disabled;
    var value = clamp(num(o.value, 0), min, max);
    var text = h('span', { 'class': 'dk-num__text' });
    var el = h('div', { 'class': 'dk-num dk-tnum', role: 'spinbutton', tabindex: '0' }, text);
    if (o.title) el.setAttribute('aria-label', o.title);
    sizeTo(el, o.width === undefined ? 64 : o.width);
    function render() {
      text.textContent = fmt(value);
      el.classList.toggle('is-disabled', disabled);
      el.setAttribute('aria-valuenow', String(value));
      el.tabIndex = disabled ? -1 : 0;
    }
    function emit(p) { if (o.onChange) o.onChange(value, p); }
    function set(v, phase, alt) {
      v = alt ? quantize(v, speed * 10) : quantize(v, Math.pow(10, -precision));
      v = clamp(v, min, max);
      if (v === value) return;
      value = v; render(); if (phase) emit(phase);
    }
    el.addEventListener('pointerdown', function (e) {
      if (disabled || e.button !== 0 || entry) return;
      e.preventDefault();
      var x0 = e.clientX, v0 = value, moved = false, mods = modsOf(e), lastX = e.clientX;
      track(function (ev) {
        if (!moved && Math.abs(ev.clientX - x0) < 3) return;
        if (!moved) { moved = true; el.classList.add('is-scrubbing'); x0 = ev.clientX; v0 = value; }
        var m = modsOf(ev);
        if (m.key !== mods.key) { x0 = ev.clientX; v0 = value; mods = m; }
        var f = mods.fine ? 0.1 : mods.fast ? 10 : 1;
        lastX = ev.clientX;
        set(v0 + (lastX - x0) * speed * f, 'drag', mods.alt);
      }, function (ev, cancelled) {
        el.classList.remove('is-scrubbing');
        if (moved) emit('end');
        else if (!cancelled) openEntry();
      });
    });
    el.addEventListener('contextmenu', function (e) {
      e.preventDefault(); e.stopPropagation();
      if (disabled || def === undefined || entry) return;
      var v = clamp(def, min, max);
      if (v !== value) { value = v; render(); emit('reset'); }
    });
    el.addEventListener('keydown', function (e) {
      if (disabled || entry) return;
      if (e.key === 'Enter') { e.preventDefault(); openEntry(); }
      else if (e.key === 'ArrowUp' || e.key === 'ArrowRight') { e.preventDefault(); set(value + speed * (e.shiftKey ? 10 : 1), 'key'); }
      else if (e.key === 'ArrowDown' || e.key === 'ArrowLeft') { e.preventDefault(); set(value - speed * (e.shiftKey ? 10 : 1), 'key'); }
    });
    var entry = null;
    function openEntry() {
      if (disabled || entry) return;
      entry = h('input', { 'class': 'dk-num__input dk-tnum', type: 'text', spellcheck: 'false' });
      entry.value = fmt.bare(value);
      el.classList.add('is-typing');
      el.appendChild(entry);
      entry.focus(); entry.select();
      entry.addEventListener('keydown', function (e) {
        e.stopPropagation();
        if (e.key === 'Enter') { e.preventDefault(); commit(); }
        else if (e.key === 'Escape') { e.preventDefault(); closeEntry(); }
      });
      entry.addEventListener('blur', commit);
      entry.addEventListener('pointerdown', function (e) { e.stopPropagation(); });
    }
    function closeEntry() { if (!entry) return; var en = entry; entry = null; el.classList.remove('is-typing'); if (en.parentNode) en.parentNode.removeChild(en); }
    function commit() { if (!entry) return; var v = parseNum(entry.value); closeEntry(); if (isFinite(v)) set(v, 'type'); }
    el.getValue = function () { return value; };
    el.setValue = function (v) { value = clamp(num(v, value), min, max); render(); };
    el.setDisabled = function (d) { disabled = !!d; render(); };
    el.openEntry = openEntry;
    render();
    return el;
  };

  /* ------------------------------------------------------------------ disclosure (Overlay / Disclosure row, Weight = Body) */
  kit.disclosure = function (o) {
    o = o || {};
    var open = !!o.open;
    /* o.weight 'section' (a title row): the row reads like a section's title row (Live FX filter), the name on the left,
     * the chevron in the section's 24 px box on the right (Kara 12-18). Otherwise (Body, the default): Figma's small row,
     * an 8 px chevron left of the name (Kara 12-18 "redo the smaller ones"). */
    var section = o.weight === 'section';
    var chev = h('span', { 'class': 'dk-disc__chev' });
    var label = h('span', { 'class': 'dk-disc__label', text: o.label || '' });
    var summary = o.summary !== undefined ? h('span', { 'class': 'dk-disc__summary', text: o.summary }) : null;
    var row = h('button', { type: 'button', 'class': 'dk-disc' + (section ? ' dk-disc--section' : ''), 'aria-expanded': 'false' },
      section ? [label, summary, h('span', { 'class': 'dk-disc__box' }, chev)] : [chev, label, summary]);
    var content = h('div', { 'class': 'dk-disc__content' });
    var gap = num(o.gap, 15);
    content.style.marginTop = px(gap);
    /* the clip is a plain block around the content (the content's margin collapses through it, so the rest layout
     * is the old one); it only gets a height and overflow: hidden while it moves */
    var clip = h('div', { 'class': 'dk-disc__clip' }, content);
    var el = h('div', { 'class': 'dk-disc-wrap' }, [row, clip]);
    var built = false;
    function build() {
      if (built || !o.content) return;
      built = true;
      var c = typeof o.content === 'function' ? o.content(content) : o.content;
      if (c && c.nodeType) content.appendChild(c);
    }
    /* Motion (UX4): the height opens on the `expand` spring and closes on `collapse` (faster), and the chevron turns
     * with the height (one spring: they start, turn around and arrive together). It can be reversed mid-way and goes
     * on from where it is, at the speed it has; the closed and the open height are walls. The height is painted in
     * whole pixels, so whatever sits below stays sharp and moves in one piece. At rest: no height, no transform, the
     * chevron is Kara's own icon for that state. Keyboard and reduced motion: it is simply open or closed. */
    var hSpring = null, fullH = 0, svg = null, moving = false;
    function paint(x) {
      if (!moving) return;
      x = clamp(x, 0, fullH);
      clip.style.height = Math.round(x) + 'px';
      /* Kara 12-18 (motion everywhere): the content settles in like a drawer's (rail.js REVEAL): it is see-through
       * while the first part of the height opens and solid well before the end; closing, it goes in the same way */
      var f = fullH > 0 ? clamp((x / fullH - 0.08) / 0.6, 0, 1) : 1, e = 1 - (1 - f) * (1 - f) * (1 - f);
      content.style.opacity = e > 0.999 ? '' : e.toFixed(3);
      /* the icon on screen is the one of the state we are going to, turned back by what is left of the way */
      var d = (fullH > 0 ? 90 * x / fullH : (open ? 90 : 0)) - (open ? 90 : 0);
      if (svg) svg.style.transform = Math.abs(d) < 0.005 ? '' : 'rotate(' + d.toFixed(2) + 'deg)';
    }
    function settle() {                                       /* it has arrived: back to the plain rest layout */
      moving = false;
      clip.classList.remove('is-animating');
      clip.style.height = ''; tidy(clip);
      content.style.opacity = ''; tidy(content);
      if (svg) { svg.style.transform = ''; tidy(svg); }
      content.hidden = !open;
    }
    function setIcon() {
      chev.textContent = '';
      svg = section ? icon(open ? 'chevron-down' : 'chevron-right-16')         /* the section tool's own icons */
        : icon(open ? 'disclosure-expanded' : 'disclosure-collapsed');
      chev.appendChild(svg);
    }
    function render() {
      if (open) build();
      setIcon();
      row.classList.toggle('is-open', open);
      row.setAttribute('aria-expanded', String(open));
      content.hidden = !open;
    }
    function toggleTo(v, animate) {
      if (v === open) return;
      var move = animate && !noMove() && el.offsetWidth > 0;
      if (!move) {
        open = v;
        if (hSpring) hSpring.stop();
        render(); settle();
        return;
      }
      /* the height on screen now: mid-way = the spring; open at rest = content + its gap; closed = 0 */
      var h0 = moving ? clamp(hSpring.x, 0, fullH) : (open ? content.offsetHeight + gap : 0);
      open = v;
      if (open) build();
      setIcon();
      row.classList.toggle('is-open', open);
      row.setAttribute('aria-expanded', String(open));
      content.hidden = false;
      clip.classList.add('is-animating');
      clip.style.height = Math.round(h0) + 'px';
      fullH = content.offsetHeight + gap;
      if (!hSpring) hSpring = motion.spring({ token: 'collapse', kind: 'px', value: h0, render: paint, onRest: settle });
      hSpring.walls(0, fullH);
      moving = true;
      var tk = open && motion.tokens.expand ? 'expand' : 'collapse';
      hSpring.set(open ? fullH : 0, { from: Math.min(h0, fullH), token: tk });
      hSpring.kick(motion.tokens[tk].kick);                   /* UX5: the click's push, as a section has it (js/layout.js applyCollapsed): the first frame already moves */
    }
    /* a click from the keyboard has detail 0: no animation */
    row.addEventListener('click', function (e) { toggleTo(!open, e.detail !== 0); if (o.onToggle) o.onToggle(open); });
    el.isOpen = function () { return open; };
    el.springs = function () { return hSpring ? { height: hSpring } : {}; };     /* for film traces */
    el.setOpen = function (v) { toggleTo(!!v, true); };       /* set by something else: you see it travel */
    el.setSummary = function (t) { if (summary) summary.textContent = t; };
    el.content = content;
    el.row = row;
    render();
    return el;
  };

  /* ------------------------------------------------------------------ reveal: a line that comes and goes (UX5)
   * reveal(node, { gap: 4, shown: true }) -> node, with node.setShown(on, animate) and node.isShown().
   * For a hint under a control that is only there in one state (Export: the line under EXR). It used to be cut in
   * and out with `hidden`, and everything under it jumped by its height. Now its height opens on the `expand`
   * spring and closes on `collapse`, like the disclosure's content, in whole pixels, with the same push. `gap` is the
   * flex gap of the stack it stands in: it opens first and closes last (a negative margin takes it back), so the
   * line and its gap are one move. At rest nothing is left on the node: shown it is the plain layout, gone it is
   * `hidden`. Turned around mid-way it goes on from where it is. Reduced motion, `animate: false` and a node that
   * is not on screen: at once. */
  kit.reveal = function (node, o) {
    o = o || {};
    var gap = num(o.gap, 0), shown = o.shown !== false, sp = null, full = 0, moving = false;
    function paint(x) {
      if (!moving) return;
      x = Math.round(clamp(x, 0, full));
      node.style.height = Math.max(0, x - gap) + 'px';
      node.style.marginTop = (Math.min(x, gap) - gap) + 'px';
    }
    function settle() {
      moving = false;
      node.style.height = ''; node.style.marginTop = ''; node.style.overflow = '';
      tidy(node);
      node.hidden = !shown;
    }
    node.hidden = !shown;
    node.setShown = function (v, animate) {
      v = !!v;
      if (v === shown) return;
      var host = node.parentNode, move = animate !== false && !noMove() && !!host && host.offsetWidth > 0;
      var h0 = moving && sp ? clamp(sp.x, 0, full) : -1;       /* mid-way: from what is on screen */
      shown = v;
      if (!move) { if (sp) sp.stop(); settle(); return; }
      node.hidden = false;
      node.style.height = ''; node.style.marginTop = '';
      full = node.getBoundingClientRect().height + gap;
      if (h0 < 0) h0 = v ? 0 : full;
      node.style.overflow = 'hidden';
      if (!sp) sp = motion.spring({ token: 'collapse', kind: 'px', value: h0, render: paint, onRest: settle });
      sp.walls(0, full);
      moving = true;
      var tk = v && motion.tokens.expand ? 'expand' : 'collapse';
      sp.set(v ? full : 0, { from: Math.min(h0, full), token: tk });
      sp.kick(motion.tokens[tk].kick);
    };
    node.isShown = function () { return shown; };
    node.springs = function () { return sp ? { height: sp } : {}; };     /* for film traces */
    return node;
  };

  /* ------------------------------------------------------------------ divider, labels, rows */
  kit.divider = function () { return h('div', { 'class': 'dk-divider', role: 'separator' }); };

  kit.label = function (text, o) {
    o = o || {};
    var cls = 'dk-label' + (o.weight === 'medium' ? ' dk-label--medium' : '') + (o.tone ? ' dk-label--' + o.tone : '') + (o.numeric ? ' dk-tnum' : '');
    var el = h('span', { 'class': cls, text: text });
    sizeTo(el, o.width);
    el.setText = function (t) { el.textContent = t; };
    return el;
  };

  kit.row = function (o, kids) {
    if (Array.isArray(o) || (o && o.nodeType)) { kids = o; o = {}; }
    o = o || {};
    var el = h('div', { 'class': 'dk-row' }, kids);
    el.style.gap = px(num(o.gap, 10));
    if (o.justify) el.style.justifyContent = o.justify === 'between' ? 'space-between' : o.justify;
    if (o.align) el.style.alignItems = o.align;
    if (o.height) el.style.height = px(o.height);
    return el;
  };
  kit.stack = function (o, kids) {
    if (Array.isArray(o) || (o && o.nodeType)) { kids = o; o = {}; }
    o = o || {};
    var el = h('div', { 'class': 'dk-stack' }, kids);
    el.style.gap = px(num(o.gap, 15));
    return el;
  };
  kit.spring = function () { return h('span', { 'class': 'dk-spring' }); };

  /* Label beside its field (rule: labels sit beside fields). field({ label, control, gap: 10, weight }) */
  kit.field = function (o) {
    o = o || {};
    var lab = kit.label(o.label || '', { weight: o.weight, width: o.labelWidth });
    var el = h('div', { 'class': 'dk-field' }, [lab, o.control]);
    el.style.gap = px(num(o.gap, 10));
    el.label = lab;
    return el;
  };

  /* ------------------------------------------------------------------ info icon + section title (Overlay / Section title) */
  /* a page that replaces another fades in (kit.css .dk-enter); the class goes when it is done */
  kit.enter = function (el) {
    if (!el || el.hidden) return el;
    el.classList.remove('dk-enter');
    void el.offsetWidth;
    el.classList.add('dk-enter');
    el.addEventListener('animationend', function done(e) { if (e.target !== el) return; el.classList.remove('dk-enter'); el.removeEventListener('animationend', done); });
    return el;
  };
  kit.infoIcon = function (text) {
    var el = h('span', { 'class': 'dk-info', tabindex: '0', role: 'img', 'aria-label': typeof text === 'string' ? text : 'More info' }, icon('info'));
    kit.tooltip(el, text);
    el.addEventListener('pointerdown', function (e) { e.stopPropagation(); });
    el.addEventListener('click', function (e) { e.stopPropagation(); });
    return el;
  };

  /* ------------------------------------------------------------------ tabs (underlined; Library sources, Rig pages)
   * kit.tabs({ options, value, title, onChange }): the line glides to the pressed tab on the `thumb` spring; keys: at once.
   * Methods: setValue(v). */
  kit.tabs = function (o) {
    var value = o.value, gliding = false, x = 0, w = 0, sx = null, sw = null;
    var bar = h('span', { 'class': 'dk-tabs__bar', 'aria-hidden': 'true' });
    var el = h('div', { 'class': 'dk-tabs', role: 'tablist', 'aria-label': o.title });
    var items = o.options.map(function (name) {
      var b = h('button', { type: 'button', 'class': 'dk-tab', role: 'tab', text: name });
      b.addEventListener('pointerdown', function (e) { if (e.button === 0 && e.pointerType === 'mouse') pick(name, true); });
      b.addEventListener('click', function (e) { pick(name, e.detail !== 0); });
      el.appendChild(b);
      return b;
    });
    el.appendChild(bar);
    el.addEventListener('keydown', function (e) {
      if (e.key !== 'ArrowLeft' && e.key !== 'ArrowRight') return;
      e.preventDefault();
      var i = o.options.indexOf(value) + (e.key === 'ArrowRight' ? 1 : -1);
      if (i < 0 || i >= items.length) return;
      pick(o.options[i], false);
      items[i].focus();
    });
    function paint() { bar.style.transform = 'translate3d(' + x.toFixed(2) + 'px,0,0) scaleX(' + (w / 100).toFixed(4) + ')'; }
    function endGlide() { gliding = false; el.classList.remove('is-gliding'); bar.style.transform = ''; }
    function rest() { if (gliding && sx.done && sw.done) endGlide(); }
    function mark() {
      items.forEach(function (b, i) {
        var on = o.options[i] === value;
        b.classList.toggle('is-selected', on);
        b.setAttribute('aria-selected', String(on));
        b.tabIndex = on ? 0 : -1;
      });
    }
    function set(v, glide) {
      var a = items[o.options.indexOf(value)], b = items[o.options.indexOf(v)];
      if (v === value || !b) return false;
      var move = glide && !motion.instant && !motion.reduced && el.offsetWidth > 0;
      var x0 = gliding ? x : a.offsetLeft, w0 = gliding ? w : a.offsetWidth;
      value = v;
      mark();
      if (!move) { if (gliding) { sx.stop(); sw.stop(); endGlide(); } return true; }
      if (!sx) {
        sx = motion.spring({ token: 'thumb', kind: 'px', value: x0, render: function (n) { x = n; paint(); }, onRest: rest });
        sw = motion.spring({ token: 'thumb', kind: 'px', value: w0, render: function (n) { w = n; paint(); }, onRest: rest });
      }
      x = x0; w = w0;
      el.classList.add('is-gliding');
      paint();
      gliding = false;                                    /* both springs are set before either may say it has arrived */
      sx.set(b.offsetLeft, { from: x0, token: 'thumb' });
      sw.set(b.offsetWidth, { from: w0, token: 'thumb' });
      gliding = true;
      rest();
      return true;
    }
    function pick(v, glide) { if (set(v, glide) && o.onChange) o.onChange(v); }
    mark();
    el.setValue = function (v) { set(v, true); };
    return el;
  };

  kit.sectionTitle = function (o) {
    o = o || {};
    var title = h('span', { 'class': 'dk-stitle__title', text: o.title || '' });
    var info = o.info ? kit.infoIcon(o.info) : null;
    var spring = h('span', { 'class': 'dk-stitle__spring' });
    /* title, info icon, then free room. (Until 12-10 the row ended with a grey detail text, "4 saved", "20 Mbps":
     * Kara took it out everywhere.) */
    var el = h('div', { 'class': 'dk-stitle' }, [title, info, spring]);
    el.titleEl = title; el.infoEl = info; el.springEl = spring;
    el.setTitle = function (t) { title.textContent = t; };
    return el;
  };
})();
