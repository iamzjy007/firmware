import os
from django.contrib.auth import get_user_model
from django.contrib.auth.password_validation import validate_password
from django.core.management.base import BaseCommand, CommandError

class Command(BaseCommand):
    help='Create the initial platform account from BOOKSTORE_ADMIN_* environment; never reset an existing account.'
    def handle(self,*args,**options):
        username=os.environ.get('BOOKSTORE_ADMIN_USERNAME','admin')
        if get_user_model().objects.filter(username=username).exists():
            self.stdout.write('Existing account preserved; no credentials changed.')
            return
        password=os.environ.get('BOOKSTORE_ADMIN_PASSWORD','')
        if not password: raise CommandError('BOOKSTORE_ADMIN_PASSWORD is required for initial account creation.')
        user=get_user_model()(username=username,email=os.environ.get('BOOKSTORE_ADMIN_EMAIL',''))
        validate_password(password,user)
        get_user_model().objects.create_superuser(username=username,email=user.email,password=password)
        self.stdout.write('Initial platform account created. Password not displayed.')
