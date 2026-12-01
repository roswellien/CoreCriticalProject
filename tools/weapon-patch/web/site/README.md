# The check on the website

The site shows `../weapon-check.js`, `../gamez-check.js`, `../mech-check.js` and `../weapon-check.css` through a page
template:

1. Copy `page-weapons-check.php` into the theme, `weapon-check.js`, `gamez-check.js` and `mech-check.js` to `assets/js/` and
   `weapon-check.css` to `assets/css/`.
2. In the theme's `functions.php`, inside the `wp_enqueue_scripts` action beside the other templates' files:

       if ( is_page_template( 'page-weapons-check.php' ) ) {
           $js  = 'assets/js/weapon-check.js';
           $css = 'assets/css/weapon-check.css';
           wp_enqueue_script( 're-weapon-check', get_theme_file_uri( $js ), array(), (string) filemtime( get_theme_file_path( $js ) ), array( 'in_footer' => true ) );
           $gz  = 'assets/js/gamez-check.js';
           wp_enqueue_script( 're-gamez-check', get_theme_file_uri( $gz ), array(), (string) filemtime( get_theme_file_path( $gz ) ), array( 'in_footer' => true ) );
           $mc  = 'assets/js/mech-check.js';
           wp_enqueue_script( 're-mech-check', get_theme_file_uri( $mc ), array( 're-weapon-check', 're-gamez-check' ), (string) filemtime( get_theme_file_path( $mc ) ), array( 'in_footer' => true ) );
           wp_enqueue_style( 're-weapon-check', get_theme_file_uri( $css ), array(), (string) filemtime( get_theme_file_path( $css ) ) );
       }

3. Make a page with the template "Weapons Check".

The page loads nothing else and sends nothing: the files are read in the browser and never uploaded or kept.
`gamez-check.js` runs its check in a Web Worker made from its own URL, so it must be served from the site itself
(same origin), as the theme's assets are. `mech-check.js` needs `weapon-check.js` before it, and reads zips with
`gamez-check.js`'s reader.
