<?php
/**
 * Template Name: Weapons Check
 *
 * The MechWarrior 3 weapons.json check: the tool is assets/js/weapon-check.js with assets/css/weapon-check.css, both
 * enqueued for this template only (functions.php). It reads the files in the browser; nothing is uploaded or kept.
 * Source: mech3-re, tools/weapon-patch/web/.
 */
get_header();
?>
<header class="hero slim">
  <div class="wrap">
    <div>
      <h1 class="display text"><?php the_title(); ?></h1>
      <p>For MechWarrior 3 1.2 modders. Give it the weapons.json you made with mech3ax's unzbd, and it says what's wrong,
        on which line, and what it does in the game. Add your weapon-rows.txt and the Mech3Msg.dll you play with to check
        your mech-lab rows too, and sounds.zrd.json from the same reader.zbd to check the sound names.</p>
    </div>
  </div>
</header>

<main id="content" class="wrap">
  <?php
  while ( have_posts() ) :
	  the_post();
	  if ( trim( get_the_content() ) ) :
		  ?>
    <div class="prose"><?php the_content(); ?></div>
		  <?php
	  endif;
  endwhile;
  ?>
  <div id="weapon-check"><p>This check needs JavaScript.</p></div>
</main>
<?php
get_footer();
